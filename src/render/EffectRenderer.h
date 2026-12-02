#pragma once

#include "capture/D3DContext.h"
#include "common/Types.h"
#include "render/OverlayManager.h"

#include <d3d11_4.h>
#include <winrt/base.h>
#include <filesystem>
#include <string>

namespace winvfx {

struct RenderItem {
    EffectKind effect = EffectKind::Genie;
    RectF startRect{};
    RectF endRect{};
    RectF anchorRect{};
    ID3D11ShaderResourceView* primarySrv = nullptr;
    ID3D11ShaderResourceView* secondarySrv = nullptr; // Used by ElasticMorph (after texture)
    float progress = 0.0f;      // For Genie/Voxel: 0=full window, 1=icon; For ElasticMorph: 0=start, 1=end
    float elapsedSec = 0.0f;
    float direction = 1.0f;     // +1 = Out, -1 = In
    int voxelCols = 32;
    int voxelRows = 20;
    float voxelSwirl = 1.0f;
    float primaryTexW = 0.0f;
    float primaryTexH = 0.0f;
    float dpiScale = 1.0f;
};

class EffectRenderer {
public:
    explicit EffectRenderer(D3DContext& d3d);

    bool Init(const std::filesystem::path& shaderDir);
    bool ReloadShaders(std::string* outError = nullptr);

    void DrawItem(const MonitorOverlay& overlay, const RenderItem& item);

private:
    bool BuildSharedStatesAndGeometry();
    bool CompileShaderPair(const std::filesystem::path& file,
                           winrt::com_ptr<ID3D11VertexShader>& outVs,
                           winrt::com_ptr<ID3D11PixelShader>& outPs,
                           winrt::com_ptr<ID3DBlob>& outVsBlob,
                           std::string* outError);

    void DrawGenie(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawVoxelTeleport(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawElasticMorph(const MonitorOverlay& overlay, const RenderItem& item);

    D3DContext& d3d_;
    std::filesystem::path shaderDir_;

    // Shared states
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11RasterizerState> rsNoCull_;
    winrt::com_ptr<ID3D11RasterizerState> rsBackCull_;
    winrt::com_ptr<ID3D11BlendState> premulBlend_;
    winrt::com_ptr<ID3D11DepthStencilState> dsDisabled_;
    winrt::com_ptr<ID3D11DepthStencilState> dsEnabled_;

    // 48x48 grid mesh (shared by Genie & ElasticMorph)
    winrt::com_ptr<ID3D11Buffer> gridVb_;
    winrt::com_ptr<ID3D11Buffer> gridIb_;
    UINT gridIndexCount_ = 0;

    // Unit 3D cube mesh (instanced by VoxelTeleport)
    winrt::com_ptr<ID3D11Buffer> cubeVb_;
    winrt::com_ptr<ID3D11Buffer> cubeIb_;
    UINT cubeIndexCount_ = 0;

    // Genie pipeline
    winrt::com_ptr<ID3D11VertexShader> genieVs_;
    winrt::com_ptr<ID3D11PixelShader> geniePs_;
    winrt::com_ptr<ID3D11InputLayout> genieLayout_;
    winrt::com_ptr<ID3D11Buffer> genieCb_;

    // Voxel Teleport pipeline
    winrt::com_ptr<ID3D11VertexShader> voxelVs_;
    winrt::com_ptr<ID3D11PixelShader> voxelPs_;
    winrt::com_ptr<ID3D11InputLayout> voxelLayout_;
    winrt::com_ptr<ID3D11Buffer> voxelCb_;

    // Elastic Morph pipeline
    winrt::com_ptr<ID3D11VertexShader> morphVs_;
    winrt::com_ptr<ID3D11PixelShader> morphPs_;
    winrt::com_ptr<ID3D11InputLayout> morphLayout_;
    winrt::com_ptr<ID3D11Buffer> morphCb_;
};

} // namespace winvfx
