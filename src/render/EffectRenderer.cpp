#include "render/EffectRenderer.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace winvfx {

namespace {

struct GridVertex {
    float u, v;
};

struct alignas(16) GenieCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
    float pinchPhase;
    float sheen;
    float pad0[2];
};

struct alignas(16) TileCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
    float gridSize[2];
    float direction;
    float intensity;
    float shapeId;
    float behaviorId;
    float waveMode;
    float tileSizePx;
    float gridOrigin[2];
    float coreGrid[2];
    float glowColor[3];
    float glowingEdges;
    float glowSizePx;
    float glowCoolTime;
    float pad0[2];
};

struct alignas(16) BlindsCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
    float direction;
    float orientation;
    float travelMode;
    float stripCount;
    float slamShake;
    float glowingEdges;
    float travelDistPx;
    float stagger;
    float glowColor[3];
    float glowSizePx;
    float glowCoolTime;
    float pad0[3];
};

struct alignas(16) ClothCB {
    float screenSize[2];
    float alpha;
    float shadeBlend;
    float sheenAmt;
    float pad0[3];
};

struct alignas(16) PortalCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
    float direction;
    float twist;
    float ringGlow;
    float startSpin;
    float endSpin;
    float pad0[3];
};

struct alignas(16) FireCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
    float direction;
    float burnFromTop;
    float flameWidth;
    float emberDensity;
    float heatShimmer;
    float burnArea;
    float emberMotion;
    float pad0;
};

struct alignas(16) MorphCB {
    float startRect[4];
    float endRect[4];
    float screenSize[2];
    float progress;
    float hasAfterTex;
    float texSize[2];
    float dpiScale;
    float overshoot;
};

} // namespace

EffectRenderer::EffectRenderer(D3DContext& d3d) : d3d_(d3d) {}

bool EffectRenderer::Init(const std::filesystem::path& shaderDir) {
    shaderDir_ = shaderDir;
    if (!BuildSharedStatesAndGeometry()) return false;
    return ReloadShaders(nullptr);
}

bool EffectRenderer::BuildSharedStatesAndGeometry() {
    auto* dev = d3d_.Device();

    // Linear clamp sampler
    D3D11_SAMPLER_DESC smp{};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(dev->CreateSamplerState(&smp, sampler_.put()))) return false;

    D3D11_RASTERIZER_DESC rs{};
    rs.FillMode = D3D11_FILL_SOLID;
    rs.CullMode = D3D11_CULL_NONE;
    if (FAILED(dev->CreateRasterizerState(&rs, rsNoCull_.put()))) return false;

    // Premultiplied alpha blending for DirectComposition
    D3D11_BLEND_DESC bs{};
    bs.RenderTarget[0].BlendEnable = TRUE;
    bs.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bs.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bs.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bs.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bs.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bs.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bs.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(dev->CreateBlendState(&bs, premulBlend_.put()))) return false;

    D3D11_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = FALSE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(dev->CreateDepthStencilState(&ds, dsDisabled_.put()))) return false;

    ds.DepthEnable = TRUE;
    ds.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    ds.DepthFunc = D3D11_COMPARISON_LESS;
    if (FAILED(dev->CreateDepthStencilState(&ds, dsEnabled_.put()))) return false;

    // 48x48 subdivided grid mesh (shared by Genie, PortalWormhole, FireBurn, ElasticMorph)
    constexpr uint32_t kGrid = 48;
    std::vector<GridVertex> gVerts;
    gVerts.reserve((kGrid + 1) * (kGrid + 1));
    for (uint32_t y = 0; y <= kGrid; ++y) {
        for (uint32_t x = 0; x <= kGrid; ++x) {
            gVerts.push_back({ static_cast<float>(x) / kGrid, static_cast<float>(y) / kGrid });
        }
    }
    std::vector<uint32_t> gIdx;
    gIdx.reserve(kGrid * kGrid * 6);
    for (uint32_t y = 0; y < kGrid; ++y) {
        for (uint32_t x = 0; x < kGrid; ++x) {
            uint32_t i0 = y * (kGrid + 1) + x;
            uint32_t i1 = i0 + 1;
            uint32_t i2 = i0 + (kGrid + 1);
            uint32_t i3 = i2 + 1;
            gIdx.push_back(i0); gIdx.push_back(i1); gIdx.push_back(i2);
            gIdx.push_back(i1); gIdx.push_back(i3); gIdx.push_back(i2);
        }
    }
    gridIndexCount_ = static_cast<UINT>(gIdx.size());

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = static_cast<UINT>(gVerts.size() * sizeof(GridVertex));
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA sd{ gVerts.data(), 0, 0 };
    if (FAILED(dev->CreateBuffer(&bd, &sd, gridVb_.put()))) return false;

    bd.ByteWidth = static_cast<UINT>(gIdx.size() * sizeof(uint32_t));
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    sd.pSysMem = gIdx.data();
    if (FAILED(dev->CreateBuffer(&bd, &sd, gridIb_.put()))) return false;

    // Unit [0..1]^2 quad mesh (instanced for Voronoi glass shards)
    const GridVertex qVerts[4] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f }
    };
    const uint32_t qIdx[6] = { 0, 1, 2, 0, 2, 3 };
    quadIndexCount_ = 6;

    bd.ByteWidth = sizeof(qVerts);
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    sd.pSysMem = qVerts;
    if (FAILED(dev->CreateBuffer(&bd, &sd, quadVb_.put()))) return false;

    bd.ByteWidth = sizeof(qIdx);
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    sd.pSysMem = qIdx;
    if (FAILED(dev->CreateBuffer(&bd, &sd, quadIb_.put()))) return false;

    // Dynamic 3D Verlet Cloth mesh (28x20 quads -> 609 vertices, 3360 indices)
    {
        D3D11_BUFFER_DESC cvb{};
        cvb.ByteWidth = ClothSimulator::kVertCount * sizeof(ClothVertex);
        cvb.Usage = D3D11_USAGE_DYNAMIC;
        cvb.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        cvb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(dev->CreateBuffer(&cvb, nullptr, clothVb_.put()))) return false;

        std::vector<uint32_t> cIdx;
        cIdx.reserve(ClothSimulator::kIndexCount);
        for (uint32_t y = 0; y < ClothSimulator::kRows; ++y) {
            for (uint32_t x = 0; x < ClothSimulator::kCols; ++x) {
                uint32_t i0 = y * ClothSimulator::kVertCols + x;
                uint32_t i1 = i0 + 1;
                uint32_t i2 = i0 + ClothSimulator::kVertCols;
                uint32_t i3 = i2 + 1;
                cIdx.push_back(i0); cIdx.push_back(i1); cIdx.push_back(i2);
                cIdx.push_back(i1); cIdx.push_back(i3); cIdx.push_back(i2);
            }
        }
        D3D11_BUFFER_DESC cib{};
        cib.ByteWidth = static_cast<UINT>(cIdx.size() * sizeof(uint32_t));
        cib.Usage = D3D11_USAGE_IMMUTABLE;
        cib.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA csd{ cIdx.data(), 0, 0 };
        if (FAILED(dev->CreateBuffer(&cib, &csd, clothIb_.put()))) return false;
    }

    // Constant buffers
    auto makeCb = [&](UINT bytes, winrt::com_ptr<ID3D11Buffer>& out) {
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = bytes;
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(dev->CreateBuffer(&cbd, nullptr, out.put()));
    };
    if (!makeCb(sizeof(GenieCB), genieCb_)) return false;
    if (!makeCb(sizeof(TileCB), tileCb_)) return false;
    if (!makeCb(sizeof(BlindsCB), blindsCb_)) return false;
    if (!makeCb(sizeof(ClothCB), clothCb_)) return false;
    if (!makeCb(sizeof(PortalCB), portalCb_)) return false;
    if (!makeCb(sizeof(FireCB), fireCb_)) return false;
    if (!makeCb(sizeof(MorphCB), morphCb_)) return false;

    return true;
}

bool EffectRenderer::CompileShaderPair(const std::filesystem::path& file,
                                       winrt::com_ptr<ID3D11VertexShader>& outVs,
                                       winrt::com_ptr<ID3D11PixelShader>& outPs,
                                       winrt::com_ptr<ID3DBlob>& outVsBlob,
                                       std::string* outError) {
    winrt::com_ptr<ID3DBlob> vsBlob, psBlob, errBlob;
    HRESULT hr = D3DCompileFromFile(
        file.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        vsBlob.put(), errBlob.put());
    if (FAILED(hr)) {
        if (outError) {
            *outError = file.filename().string() + " VS error: " +
                        (errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()),
                                               errBlob->GetBufferSize())
                                 : "compile failed");
        }
        return false;
    }

    errBlob = nullptr;
    hr = D3DCompileFromFile(
        file.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
        psBlob.put(), errBlob.put());
    if (FAILED(hr)) {
        if (outError) {
            *outError = file.filename().string() + " PS error: " +
                        (errBlob ? std::string(static_cast<const char*>(errBlob->GetBufferPointer()),
                                               errBlob->GetBufferSize())
                                 : "compile failed");
        }
        return false;
    }

    winrt::com_ptr<ID3D11VertexShader> vs;
    winrt::com_ptr<ID3D11PixelShader> ps;
    if (FAILED(d3d_.Device()->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs.put()))) {
        return false;
    }
    if (FAILED(d3d_.Device()->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, ps.put()))) {
        return false;
    }

    outVs = std::move(vs);
    outPs = std::move(ps);
    outVsBlob = std::move(vsBlob);
    return true;
}

bool EffectRenderer::ReloadShaders(std::string* outError) {
    auto* dev = d3d_.Device();
    bool ok = true;

    auto reloadUvPipeline = [&](const wchar_t* filename,
                                winrt::com_ptr<ID3D11VertexShader>& dstVs,
                                winrt::com_ptr<ID3D11PixelShader>& dstPs,
                                winrt::com_ptr<ID3D11InputLayout>& dstLayout) {
        winrt::com_ptr<ID3D11VertexShader> vs;
        winrt::com_ptr<ID3D11PixelShader> ps;
        winrt::com_ptr<ID3DBlob> vsBlob;
        if (CompileShaderPair(shaderDir_ / filename, vs, ps, vsBlob, outError)) {
            D3D11_INPUT_ELEMENT_DESC desc[] = {
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }
            };
            winrt::com_ptr<ID3D11InputLayout> layout;
            if (SUCCEEDED(dev->CreateInputLayout(desc, _countof(desc),
                                                 vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), layout.put()))) {
                dstVs = std::move(vs);
                dstPs = std::move(ps);
                dstLayout = std::move(layout);
                return;
            }
        }
        ok = false;
    };

    reloadUvPipeline(L"genie.hlsl", genieVs_, geniePs_, genieLayout_);
    reloadUvPipeline(L"tile_effect.hlsl", tileVs_, tilePs_, tileLayout_);
    reloadUvPipeline(L"blinds.hlsl", blindsVs_, blindsPs_, blindsLayout_);
    reloadUvPipeline(L"portal_wormhole.hlsl", portalVs_, portalPs_, portalLayout_);
    reloadUvPipeline(L"fire_burn.hlsl", fireVs_, firePs_, fireLayout_);
    reloadUvPipeline(L"elastic_morph.hlsl", morphVs_, morphPs_, morphLayout_);

    // Cloth Simulation pipeline (POSITION + NORMAL + TEXCOORD0)
    {
        winrt::com_ptr<ID3D11VertexShader> vs;
        winrt::com_ptr<ID3D11PixelShader> ps;
        winrt::com_ptr<ID3DBlob> vsBlob;
        if (CompileShaderPair(shaderDir_ / L"cloth_sim.hlsl", vs, ps, vsBlob, outError)) {
            D3D11_INPUT_ELEMENT_DESC desc[] = {
                { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0,  0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
            };
            winrt::com_ptr<ID3D11InputLayout> layout;
            if (SUCCEEDED(dev->CreateInputLayout(desc, _countof(desc),
                                                 vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), layout.put()))) {
                clothVs_ = std::move(vs);
                clothPs_ = std::move(ps);
                clothLayout_ = std::move(layout);
            } else {
                ok = false;
            }
        } else {
            ok = false;
        }
    }
    return ok;
}

void EffectRenderer::DrawItem(const MonitorOverlay& overlay, const RenderItem& item) {
    if (!item.primarySrv) return;

    switch (item.effect) {
    case EffectKind::Genie:
        DrawGenie(overlay, item);
        break;
    case EffectKind::TileEffect:
        DrawTileEffect(overlay, item);
        break;
    case EffectKind::Blinds:
        DrawBlinds(overlay, item);
        break;
    case EffectKind::ClothSim:
        DrawClothSim(overlay, item);
        break;
    case EffectKind::PortalWormhole:
        DrawPortalWormhole(overlay, item);
        break;
    case EffectKind::FireBurn:
        DrawFireBurn(overlay, item);
        break;
    case EffectKind::ElasticMorph:
        DrawElasticMorph(overlay, item);
        break;
    }
}

void EffectRenderer::DrawGenie(const MonitorOverlay& ov, const RenderItem& item) {
    if (!genieVs_ || !geniePs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);

    GenieCB cb{};
    cb.windowRect[0] = item.startRect.left - ox;
    cb.windowRect[1] = item.startRect.top - oy;
    cb.windowRect[2] = item.startRect.right - ox;
    cb.windowRect[3] = item.startRect.bottom - oy;
    cb.anchorRect[0] = item.anchorRect.left - ox;
    cb.anchorRect[1] = item.anchorRect.top - oy;
    cb.anchorRect[2] = item.anchorRect.right - ox;
    cb.anchorRect[3] = item.anchorRect.bottom - oy;
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.progress = item.progress;
    cb.time = item.elapsedSec;
    cb.pinchPhase = std::clamp(item.param0 > 0.05f ? item.param0 : 0.55f, 0.25f, 0.90f);
    cb.sheen = std::clamp(item.param1, 0.0f, 0.50f);

    ctx->UpdateSubresource(genieCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(GridVertex), offset = 0;
    ID3D11Buffer* vb = gridVb_.get();
    ID3D11Buffer* cbuf = genieCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(genieLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(gridIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(genieVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(geniePs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsDisabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexed(gridIndexCount_, 0, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

void EffectRenderer::DrawTileEffect(const MonitorOverlay& ov, const RenderItem& item) {
    if (!tileVs_ || !tilePs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);
    float w = std::max(1.0f, item.startRect.Width());
    float h = std::max(1.0f, item.startRect.Height());

    int shape = std::clamp(static_cast<int>(std::round(item.param0)), 0, 4);
    int behavior = std::clamp(static_cast<int>(std::round(item.param1)), 0, 5);
    int waveMode = std::clamp(static_cast<int>(std::round(item.param2)), 0, 3);
    float tileSizePx = std::clamp(item.param3 >= 4.0f ? item.param3 : 56.0f, 4.0f, 140.0f);
    float intensity = std::clamp(item.param4 > 0.05f ? item.param4 : 1.0f, 0.35f, 2.5f);
    float glowingEdges = item.param5;
    float glowSizePx = std::clamp(item.param6 > 0.5f ? item.param6 : 6.0f, 1.5f, 32.0f);
    float glowCoolTime = std::clamp(item.param7, 0.0f, 0.55f);

    // Safe GPU instance cap (65,536 instances allows true 4px tiles on typical windows without TDR on 4K)
    constexpr float kMaxInstances = 65536.0f;

    int coreCols = 8, coreRows = 6;
    int instCols = 8, instRows = 6;
    UINT instanceCount = 48;
    float originX = 0.0f, originY = 0.0f;

    if (shape == 1) {
        // Perfect pointy-top Regular Hexagons (row stride = hexW * sqrt(3)/2)
        constexpr float kRowRatio = 0.86602540f;
        float hexW = tileSizePx;
        float minHexW = std::sqrt((w * h) / (kRowRatio * (kMaxInstances * 0.80f)));
        hexW = std::max(hexW, std::max(4.0f, minHexW));
        tileSizePx = hexW;
        float rowStep = hexW * kRowRatio;
        coreCols = std::max(2, static_cast<int>(std::ceil(w / hexW)));
        coreRows = std::max(2, static_cast<int>(std::ceil(h / rowStep)));
        instCols = coreCols + 3;
        instRows = coreRows + 3;
        instanceCount = static_cast<UINT>(instCols * instRows);
        originX = -1.0f;
        originY = -1.0f;
    } else if (shape == 3) {
        // Interlocking 45-degree Diamonds
        float diaSz = tileSizePx * 1.35f;
        float minDiaSz = std::sqrt((w * h) / (0.5f * (kMaxInstances * 0.80f)));
        diaSz = std::max(diaSz, std::max(5.4f, minDiaSz));
        tileSizePx = diaSz / 1.35f;
        float rowStep = diaSz * 0.5f;
        coreCols = std::max(2, static_cast<int>(std::ceil(w / diaSz)));
        coreRows = std::max(2, static_cast<int>(std::ceil(h / rowStep)));
        instCols = coreCols + 3;
        instRows = coreRows + 3;
        instanceCount = static_cast<UINT>(instCols * instRows);
        originX = -1.0f;
        originY = -1.0f;
    } else if (shape == 4) {
        // Tetris Tetrominoes: 4 exact pieces per 4x4 macro-block!
        float blockSz = tileSizePx;
        float minBlockSz = std::sqrt((w * h) / (4.0f * (kMaxInstances * 0.80f)));
        blockSz = std::max(blockSz, std::max(4.0f, minBlockSz));
        tileSizePx = blockSz;
        float macroSz = blockSz * 4.0f;
        coreCols = std::max(1, static_cast<int>(std::ceil(w / macroSz)));
        coreRows = std::max(1, static_cast<int>(std::ceil(h / macroSz)));
        instCols = coreCols;
        instRows = coreRows;
        instanceCount = static_cast<UINT>(coreCols * coreRows * 4);
        originX = 0.0f;
        originY = 0.0f;
    } else {
        // Square Grid (0) or Circles (2): true 4px support up to 65,536 tiles!
        float sqSz = std::max(tileSizePx, std::sqrt((w * h) / kMaxInstances));
        coreCols = std::max(2, static_cast<int>(std::round(w / sqSz)));
        coreRows = std::max(2, static_cast<int>(std::round(h / sqSz)));
        instCols = coreCols;
        instRows = coreRows;
        instanceCount = static_cast<UINT>(instCols * instRows);
        originX = 0.0f;
        originY = 0.0f;
    }

    TileCB cb{};
    cb.windowRect[0] = item.startRect.left - ox;
    cb.windowRect[1] = item.startRect.top - oy;
    cb.windowRect[2] = item.startRect.right - ox;
    cb.windowRect[3] = item.startRect.bottom - oy;
    cb.anchorRect[0] = item.anchorRect.left - ox;
    cb.anchorRect[1] = item.anchorRect.top - oy;
    cb.anchorRect[2] = item.anchorRect.right - ox;
    cb.anchorRect[3] = item.anchorRect.bottom - oy;
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.progress = item.progress;
    cb.time = item.elapsedSec;
    cb.gridSize[0] = static_cast<float>(instCols);
    cb.gridSize[1] = static_cast<float>(instRows);
    cb.direction = item.direction;
    cb.intensity = intensity;
    cb.shapeId = static_cast<float>(shape);
    cb.behaviorId = static_cast<float>(behavior);
    cb.waveMode = static_cast<float>(waveMode);
    cb.tileSizePx = tileSizePx;
    cb.gridOrigin[0] = originX;
    cb.gridOrigin[1] = originY;
    cb.coreGrid[0] = static_cast<float>(coreCols);
    cb.coreGrid[1] = static_cast<float>(coreRows);
    cb.glowColor[0] = static_cast<float>((item.glowColor >> 16) & 0xFFu) / 255.0f;
    cb.glowColor[1] = static_cast<float>((item.glowColor >> 8) & 0xFFu) / 255.0f;
    cb.glowColor[2] = static_cast<float>(item.glowColor & 0xFFu) / 255.0f;
    cb.glowingEdges = glowingEdges;
    cb.glowSizePx = glowSizePx;
    cb.glowCoolTime = glowCoolTime;

    ctx->UpdateSubresource(tileCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(GridVertex), offset = 0;
    ID3D11Buffer* vb = quadVb_.get();
    ID3D11Buffer* cbuf = tileCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(tileLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(quadIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(tileVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(tilePs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsEnabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexedInstanced(quadIndexCount_, instanceCount, 0, 0, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

void EffectRenderer::DrawBlinds(const MonitorOverlay& ov, const RenderItem& item) {
    if (!blindsVs_ || !blindsPs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);
    float w = std::max(1.0f, item.startRect.Width());
    float h = std::max(1.0f, item.startRect.Height());

    int orient = std::clamp(static_cast<int>(std::round(item.param0)), 0, 2);
    int travel = std::clamp(static_cast<int>(std::round(item.param1)), 0, 2);
    float stripThick = std::clamp(item.param2 > 8.0f ? item.param2 : 48.0f, 16.0f, 160.0f);
    float slamShake = item.param3;
    float glowingEdges = item.param4;
    float travelDistPx = std::clamp(item.param5 > 20.0f ? item.param5 : 520.0f, 80.0f, 1400.0f);
    float stagger = std::clamp(item.param6, 0.0f, 2.00f);
    float glowSizePx = std::clamp(item.param7 > 1.0f ? item.param7 : 10.0f, 2.0f, 36.0f);
    float glowCoolTime = std::clamp(item.param8 > 0.02f ? item.param8 : 0.24f, 0.08f, 0.55f);

    float spanCut = h;
    if (orient == 1) spanCut = w;
    else if (orient == 2) spanCut = (w + h) * 0.70710678f;

    int strips = std::clamp(static_cast<int>(std::round(spanCut / stripThick)), 2, 64);
    int halves = (travel == 1) ? 2 : 1;

    BlindsCB cb{};
    cb.windowRect[0] = item.startRect.left - ox;
    cb.windowRect[1] = item.startRect.top - oy;
    cb.windowRect[2] = item.startRect.right - ox;
    cb.windowRect[3] = item.startRect.bottom - oy;
    cb.anchorRect[0] = item.anchorRect.left - ox;
    cb.anchorRect[1] = item.anchorRect.top - oy;
    cb.anchorRect[2] = item.anchorRect.right - ox;
    cb.anchorRect[3] = item.anchorRect.bottom - oy;
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.progress = item.progress;
    cb.time = item.elapsedSec;
    cb.direction = item.direction;
    cb.orientation = static_cast<float>(orient);
    cb.travelMode = static_cast<float>(travel);
    cb.stripCount = static_cast<float>(strips);
    cb.slamShake = slamShake;
    cb.glowingEdges = glowingEdges;
    cb.travelDistPx = travelDistPx;
    cb.stagger = stagger;
    cb.glowColor[0] = static_cast<float>((item.glowColor >> 16) & 0xFFu) / 255.0f;
    cb.glowColor[1] = static_cast<float>((item.glowColor >> 8) & 0xFFu) / 255.0f;
    cb.glowColor[2] = static_cast<float>(item.glowColor & 0xFFu) / 255.0f;
    cb.glowSizePx = glowSizePx;
    cb.glowCoolTime = glowCoolTime;

    ctx->UpdateSubresource(blindsCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(GridVertex), offset = 0;
    ID3D11Buffer* vb = quadVb_.get();
    ID3D11Buffer* cbuf = blindsCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(blindsLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(quadIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(blindsVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(blindsPs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsDisabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexedInstanced(quadIndexCount_, static_cast<UINT>(strips * halves), 0, 0, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

void EffectRenderer::DrawClothSim(const MonitorOverlay& ov, const RenderItem& item) {
    if (!clothVs_ || !clothPs_ || !clothVb_ || !item.clothSim || !item.clothSim->IsInitialized()) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);

    float alpha = 1.0f;
    float shadeBlend = 0.0f;
    item.clothSim->ExportVertices(ox, oy, item.progress, clothScratchVerts_, alpha, shadeBlend);
    if (clothScratchVerts_.size() != ClothSimulator::kVertCount) return;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (SUCCEEDED(ctx->Map(clothVb_.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        std::memcpy(mapped.pData, clothScratchVerts_.data(),
                    clothScratchVerts_.size() * sizeof(ClothVertex));
        ctx->Unmap(clothVb_.get(), 0);
    } else {
        return;
    }

    ClothCB cb{};
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.alpha = alpha;
    cb.shadeBlend = shadeBlend;
    cb.sheenAmt = std::clamp(item.param0, 0.0f, 2.5f);
    ctx->UpdateSubresource(clothCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(ClothVertex), offset = 0;
    ID3D11Buffer* vb = clothVb_.get();
    ID3D11Buffer* cbuf = clothCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(clothLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(clothIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(clothVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(clothPs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsEnabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexed(ClothSimulator::kIndexCount, 0, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

void EffectRenderer::DrawPortalWormhole(const MonitorOverlay& ov, const RenderItem& item) {
    if (!portalVs_ || !portalPs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);

    PortalCB cb{};
    cb.windowRect[0] = item.startRect.left - ox;
    cb.windowRect[1] = item.startRect.top - oy;
    cb.windowRect[2] = item.startRect.right - ox;
    cb.windowRect[3] = item.startRect.bottom - oy;
    cb.anchorRect[0] = item.anchorRect.left - ox;
    cb.anchorRect[1] = item.anchorRect.top - oy;
    cb.anchorRect[2] = item.anchorRect.right - ox;
    cb.anchorRect[3] = item.anchorRect.bottom - oy;
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.progress = item.progress;
    cb.time = item.elapsedSec;
    cb.direction = item.direction;
    cb.twist = std::clamp(item.param0 > 0.05f ? item.param0 : 1.5f, 0.15f, 6.0f);
    cb.ringGlow = std::clamp(item.param1, 0.0f, 2.5f);
    cb.startSpin = std::clamp(item.param2, 0.0f, 2.5f);
    cb.endSpin = std::clamp(item.param3, 0.0f, 4.0f);

    ctx->UpdateSubresource(portalCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(GridVertex), offset = 0;
    ID3D11Buffer* vb = gridVb_.get();
    ID3D11Buffer* cbuf = portalCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(portalLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(gridIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(portalVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(portalPs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsDisabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexed(gridIndexCount_, 0, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

void EffectRenderer::DrawFireBurn(const MonitorOverlay& ov, const RenderItem& item) {
    if (!fireVs_ || !firePs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);

    FireCB cb{};
    cb.windowRect[0] = item.startRect.left - ox;
    cb.windowRect[1] = item.startRect.top - oy;
    cb.windowRect[2] = item.startRect.right - ox;
    cb.windowRect[3] = item.startRect.bottom - oy;
    cb.anchorRect[0] = item.anchorRect.left - ox;
    cb.anchorRect[1] = item.anchorRect.top - oy;
    cb.anchorRect[2] = item.anchorRect.right - ox;
    cb.anchorRect[3] = item.anchorRect.bottom - oy;
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.progress = item.progress;
    cb.time = item.elapsedSec;
    cb.direction = item.direction;
    cb.burnFromTop = item.param0;
    cb.flameWidth = std::clamp(item.param1 > 0.05f ? item.param1 : 1.0f, 0.35f, 2.0f);
    cb.emberDensity = std::clamp(item.param2, 0.0f, 2.5f);
    cb.heatShimmer = std::clamp(item.param3, 0.0f, 2.5f);
    cb.burnArea = std::clamp(item.param4 > 0.05f ? item.param4 : 1.0f, 0.20f, 2.5f);
    cb.emberMotion = std::clamp(item.param5, 0.0f, 4.0f);

    ctx->UpdateSubresource(fireCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(GridVertex), offset = 0;
    ID3D11Buffer* vb = gridVb_.get();
    ID3D11Buffer* cbuf = fireCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(fireLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(gridIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(fireVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(firePs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsDisabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexed(gridIndexCount_, 0, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    ctx->PSSetShaderResources(0, 1, &nullSrv);
}

void EffectRenderer::DrawElasticMorph(const MonitorOverlay& ov, const RenderItem& item) {
    if (!morphVs_ || !morphPs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);

    MorphCB cb{};
    cb.startRect[0] = item.startRect.left - ox;
    cb.startRect[1] = item.startRect.top - oy;
    cb.startRect[2] = item.startRect.right - ox;
    cb.startRect[3] = item.startRect.bottom - oy;
    cb.endRect[0] = item.endRect.left - ox;
    cb.endRect[1] = item.endRect.top - oy;
    cb.endRect[2] = item.endRect.right - ox;
    cb.endRect[3] = item.endRect.bottom - oy;
    cb.screenSize[0] = static_cast<float>(ov.width);
    cb.screenSize[1] = static_cast<float>(ov.height);
    cb.progress = item.progress;
    cb.hasAfterTex = item.secondarySrv ? 1.0f : 0.0f;
    cb.texSize[0] = item.primaryTexW > 0.0f ? item.primaryTexW : item.startRect.Width();
    cb.texSize[1] = item.primaryTexH > 0.0f ? item.primaryTexH : item.startRect.Height();
    cb.dpiScale = item.dpiScale > 0.5f ? item.dpiScale : 1.0f;
    cb.overshoot = std::clamp(item.param0, 0.0f, 0.06f);

    ctx->UpdateSubresource(morphCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(GridVertex), offset = 0;
    ID3D11Buffer* vb = gridVb_.get();
    ID3D11Buffer* cbuf = morphCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srvs[2] = {
        item.primarySrv,
        item.secondarySrv ? item.secondarySrv : item.primarySrv
    };

    ctx->IASetInputLayout(morphLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(gridIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(morphVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(morphPs_.get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, &cbuf);
    ctx->PSSetShaderResources(0, 2, srvs);
    ctx->PSSetSamplers(0, 1, &smp);

    ctx->RSSetState(rsNoCull_.get());
    ctx->OMSetDepthStencilState(dsDisabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexed(gridIndexCount_, 0, 0);

    ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
    ctx->PSSetShaderResources(0, 2, nullSrvs);
}

} // namespace winvfx
