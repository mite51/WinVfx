#include "render/EffectRenderer.h"

#include <d3dcompiler.h>
#include <algorithm>
#include <vector>

namespace winvfx {

namespace {

struct GridVertex {
    float u, v;
};

struct CubeVertex {
    float px, py, pz;
    float nx, ny, nz;
    float u, v;
};

struct alignas(16) GenieCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
};

struct alignas(16) VoxelCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
    float gridSize[2];
    float swirlAmount;
    float direction;
};

struct alignas(16) MorphCB {
    float startRect[4];
    float endRect[4];
    float screenSize[2];
    float progress;
    float hasAfterTex;
    float texSize[2];
    float dpiScale;
    float pad0;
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

    rs.CullMode = D3D11_CULL_BACK;
    rs.FrontCounterClockwise = FALSE;
    if (FAILED(dev->CreateRasterizerState(&rs, rsBackCull_.put()))) return false;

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

    // 48x48 subdivided grid mesh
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

    // Unit 3D cube mesh (24 vertices, 36 indices; -Z is front face facing viewer in screen pixel space!)
    // Screen Y points DOWN (+Y down), so top-left is (-0.5, -0.5, -0.5) with uv=(0,0)
    const CubeVertex cVerts[24] = {
        // Front face (-Z, facing viewer)
        { -0.5f, -0.5f, -0.5f,  0,  0, -1, 0, 0 },
        {  0.5f, -0.5f, -0.5f,  0,  0, -1, 1, 0 },
        {  0.5f,  0.5f, -0.5f,  0,  0, -1, 1, 1 },
        { -0.5f,  0.5f, -0.5f,  0,  0, -1, 0, 1 },
        // Back face (+Z)
        {  0.5f, -0.5f,  0.5f,  0,  0,  1, 0, 0 },
        { -0.5f, -0.5f,  0.5f,  0,  0,  1, 1, 0 },
        { -0.5f,  0.5f,  0.5f,  0,  0,  1, 1, 1 },
        {  0.5f,  0.5f,  0.5f,  0,  0,  1, 0, 1 },
        // Left face (-X)
        { -0.5f, -0.5f,  0.5f, -1,  0,  0, 0.5f, 0.5f },
        { -0.5f, -0.5f, -0.5f, -1,  0,  0, 0.5f, 0.5f },
        { -0.5f,  0.5f, -0.5f, -1,  0,  0, 0.5f, 0.5f },
        { -0.5f,  0.5f,  0.5f, -1,  0,  0, 0.5f, 0.5f },
        // Right face (+X)
        {  0.5f, -0.5f, -0.5f,  1,  0,  0, 0.5f, 0.5f },
        {  0.5f, -0.5f,  0.5f,  1,  0,  0, 0.5f, 0.5f },
        {  0.5f,  0.5f,  0.5f,  1,  0,  0, 0.5f, 0.5f },
        {  0.5f,  0.5f, -0.5f,  1,  0,  0, 0.5f, 0.5f },
        // Top face (-Y in screen coords)
        { -0.5f, -0.5f,  0.5f,  0, -1,  0, 0.5f, 0.5f },
        {  0.5f, -0.5f,  0.5f,  0, -1,  0, 0.5f, 0.5f },
        {  0.5f, -0.5f, -0.5f,  0, -1,  0, 0.5f, 0.5f },
        { -0.5f, -0.5f, -0.5f,  0, -1,  0, 0.5f, 0.5f },
        // Bottom face (+Y in screen coords)
        { -0.5f,  0.5f, -0.5f,  0,  1,  0, 0.5f, 0.5f },
        {  0.5f,  0.5f, -0.5f,  0,  1,  0, 0.5f, 0.5f },
        {  0.5f,  0.5f,  0.5f,  0,  1,  0, 0.5f, 0.5f },
        { -0.5f,  0.5f,  0.5f,  0,  1,  0, 0.5f, 0.5f },
    };

    uint32_t cIdx[36];
    for (uint32_t f = 0; f < 6; ++f) {
        uint32_t b = f * 4;
        cIdx[f * 6 + 0] = b + 0;
        cIdx[f * 6 + 1] = b + 1;
        cIdx[f * 6 + 2] = b + 2;
        cIdx[f * 6 + 3] = b + 0;
        cIdx[f * 6 + 4] = b + 2;
        cIdx[f * 6 + 5] = b + 3;
    }
    cubeIndexCount_ = 36;

    bd.ByteWidth = sizeof(cVerts);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    sd.pSysMem = cVerts;
    if (FAILED(dev->CreateBuffer(&bd, &sd, cubeVb_.put()))) return false;

    bd.ByteWidth = sizeof(cIdx);
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    sd.pSysMem = cIdx;
    if (FAILED(dev->CreateBuffer(&bd, &sd, cubeIb_.put()))) return false;

    // Constant buffers
    auto makeCb = [&](UINT bytes, winrt::com_ptr<ID3D11Buffer>& out) {
        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = bytes;
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        return SUCCEEDED(dev->CreateBuffer(&cbd, nullptr, out.put()));
    };
    if (!makeCb(sizeof(GenieCB), genieCb_)) return false;
    if (!makeCb(sizeof(VoxelCB), voxelCb_)) return false;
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

    // 1. Genie
    {
        winrt::com_ptr<ID3D11VertexShader> vs;
        winrt::com_ptr<ID3D11PixelShader> ps;
        winrt::com_ptr<ID3DBlob> vsBlob;
        if (CompileShaderPair(shaderDir_ / "genie.hlsl", vs, ps, vsBlob, outError)) {
            D3D11_INPUT_ELEMENT_DESC desc[] = {
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }
            };
            winrt::com_ptr<ID3D11InputLayout> layout;
            if (SUCCEEDED(dev->CreateInputLayout(desc, _countof(desc),
                                                 vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), layout.put()))) {
                genieVs_ = std::move(vs);
                geniePs_ = std::move(ps);
                genieLayout_ = std::move(layout);
            } else {
                ok = false;
            }
        } else {
            ok = false;
        }
    }

    // 2. Voxel Teleport
    {
        winrt::com_ptr<ID3D11VertexShader> vs;
        winrt::com_ptr<ID3D11PixelShader> ps;
        winrt::com_ptr<ID3DBlob> vsBlob;
        if (CompileShaderPair(shaderDir_ / "voxel_teleport.hlsl", vs, ps, vsBlob, outError)) {
            D3D11_INPUT_ELEMENT_DESC desc[] = {
                { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,  D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 }
            };
            winrt::com_ptr<ID3D11InputLayout> layout;
            if (SUCCEEDED(dev->CreateInputLayout(desc, _countof(desc),
                                                 vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), layout.put()))) {
                voxelVs_ = std::move(vs);
                voxelPs_ = std::move(ps);
                voxelLayout_ = std::move(layout);
            } else {
                ok = false;
            }
        } else {
            ok = false;
        }
    }

    // 3. Elastic Morph
    {
        winrt::com_ptr<ID3D11VertexShader> vs;
        winrt::com_ptr<ID3D11PixelShader> ps;
        winrt::com_ptr<ID3DBlob> vsBlob;
        if (CompileShaderPair(shaderDir_ / "elastic_morph.hlsl", vs, ps, vsBlob, outError)) {
            D3D11_INPUT_ELEMENT_DESC desc[] = {
                { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }
            };
            winrt::com_ptr<ID3D11InputLayout> layout;
            if (SUCCEEDED(dev->CreateInputLayout(desc, _countof(desc),
                                                 vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), layout.put()))) {
                morphVs_ = std::move(vs);
                morphPs_ = std::move(ps);
                morphLayout_ = std::move(layout);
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
    case EffectKind::VoxelTeleport:
        DrawVoxelTeleport(overlay, item);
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

void EffectRenderer::DrawVoxelTeleport(const MonitorOverlay& ov, const RenderItem& item) {
    if (!voxelVs_ || !voxelPs_) return;
    auto* ctx = d3d_.Context();

    float ox = static_cast<float>(ov.bounds.left);
    float oy = static_cast<float>(ov.bounds.top);
    int cols = std::clamp(item.voxelCols, 4, 80);
    int rows = std::clamp(item.voxelRows, 4, 60);

    VoxelCB cb{};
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
    cb.gridSize[0] = static_cast<float>(cols);
    cb.gridSize[1] = static_cast<float>(rows);
    cb.swirlAmount = item.voxelSwirl;
    cb.direction = item.direction;

    ctx->UpdateSubresource(voxelCb_.get(), 0, nullptr, &cb, 0, 0);

    UINT stride = sizeof(CubeVertex), offset = 0;
    ID3D11Buffer* vb = cubeVb_.get();
    ID3D11Buffer* cbuf = voxelCb_.get();
    ID3D11SamplerState* smp = sampler_.get();
    ID3D11ShaderResourceView* srv = item.primarySrv;

    ctx->IASetInputLayout(voxelLayout_.get());
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetIndexBuffer(cubeIb_.get(), DXGI_FORMAT_R32_UINT, 0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    ctx->VSSetShader(voxelVs_.get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &cbuf);

    ctx->PSSetShader(voxelPs_.get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, &smp);

    // CRITICAL: Backface culling MUST be enabled for 3D voxel cubes! With rsNoCull_ and
    // voxelDepth == 0 at rest (eased == 0), the horizontally-mirrored back face overdraws
    // the front face of every flat voxel cell, scrambling text and duplicating borders.
    ctx->RSSetState(rsBackCull_.get());
    ctx->OMSetDepthStencilState(dsEnabled_.get(), 0);
    float bf[4] = { 0, 0, 0, 0 };
    ctx->OMSetBlendState(premulBlend_.get(), bf, 0xFFFFFFFF);

    ctx->DrawIndexedInstanced(cubeIndexCount_, static_cast<UINT>(cols * rows), 0, 0, 0);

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
