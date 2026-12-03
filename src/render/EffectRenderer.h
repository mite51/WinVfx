#pragma once

#include "capture/D3DContext.h"
#include "common/Types.h"
#include "render/ClothSimulator.h"
#include "render/OverlayManager.h"

#include <d3d11_4.h>
#include <winrt/base.h>
#include <filesystem>
#include <string>
#include <vector>

namespace winvfx {

struct RenderItem {
    EffectKind effect = EffectKind::Genie;
    RectF startRect{};
    RectF endRect{};
    RectF anchorRect{};
    ID3D11ShaderResourceView* primarySrv = nullptr;
    ID3D11ShaderResourceView* secondarySrv = nullptr; // Used by ElasticMorph (after texture)
    float progress = 0.0f;      // 0 = intact flat window, 1 = fully transitioned
    float elapsedSec = 0.0f;
    float direction = 1.0f;     // +1 = Out (Min/Close), -1 = In (Open/Restore)
    float primaryTexW = 0.0f;
    float primaryTexH = 0.0f;
    float dpiScale = 1.0f;
    float param0 = 0.0f;
    float param1 = 0.0f;
    float param2 = 0.0f;
    float param3 = 0.0f;
    float param4 = 0.0f;
    float param5 = 0.0f;
    float param6 = 0.0f;
    float param7 = 0.0f;
    float param8 = 0.0f;
    uint32_t glowColor = 0xFF7414u;
    const ClothSimulator* clothSim = nullptr;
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
    void DrawTileEffect(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawBlinds(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawClothSim(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawPortalWormhole(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawFireBurn(const MonitorOverlay& overlay, const RenderItem& item);
    void DrawElasticMorph(const MonitorOverlay& overlay, const RenderItem& item);

    D3DContext& d3d_;
    std::filesystem::path shaderDir_;

    // Shared states
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11RasterizerState> rsNoCull_;
    winrt::com_ptr<ID3D11BlendState> premulBlend_;
    winrt::com_ptr<ID3D11DepthStencilState> dsDisabled_;
    winrt::com_ptr<ID3D11DepthStencilState> dsEnabled_;

    // 48x48 grid mesh (shared by Genie, PortalWormhole, FireBurn, ElasticMorph)
    winrt::com_ptr<ID3D11Buffer> gridVb_;
    winrt::com_ptr<ID3D11Buffer> gridIb_;
    UINT gridIndexCount_ = 0;

    // Unit quad mesh (instanced by GlassShatter Voronoi shards)
    winrt::com_ptr<ID3D11Buffer> quadVb_;
    winrt::com_ptr<ID3D11Buffer> quadIb_;
    UINT quadIndexCount_ = 0;

    // Genie pipeline
    winrt::com_ptr<ID3D11VertexShader> genieVs_;
    winrt::com_ptr<ID3D11PixelShader> geniePs_;
    winrt::com_ptr<ID3D11InputLayout> genieLayout_;
    winrt::com_ptr<ID3D11Buffer> genieCb_;

    // Tile Effect (multi-shape instanced tiles) pipeline
    winrt::com_ptr<ID3D11VertexShader> tileVs_;
    winrt::com_ptr<ID3D11PixelShader> tilePs_;
    winrt::com_ptr<ID3D11InputLayout> tileLayout_;
    winrt::com_ptr<ID3D11Buffer> tileCb_;

    // Blinds (sliced strips) pipeline
    winrt::com_ptr<ID3D11VertexShader> blindsVs_;
    winrt::com_ptr<ID3D11PixelShader> blindsPs_;
    winrt::com_ptr<ID3D11InputLayout> blindsLayout_;
    winrt::com_ptr<ID3D11Buffer> blindsCb_;

    // Cloth Simulation (dynamic 3D Verlet mesh) pipeline
    winrt::com_ptr<ID3D11Buffer> clothVb_;
    winrt::com_ptr<ID3D11Buffer> clothIb_;
    winrt::com_ptr<ID3D11VertexShader> clothVs_;
    winrt::com_ptr<ID3D11PixelShader> clothPs_;
    winrt::com_ptr<ID3D11InputLayout> clothLayout_;
    winrt::com_ptr<ID3D11Buffer> clothCb_;
    std::vector<ClothVertex> clothScratchVerts_;

    // Portal / Wormhole pipeline
    winrt::com_ptr<ID3D11VertexShader> portalVs_;
    winrt::com_ptr<ID3D11PixelShader> portalPs_;
    winrt::com_ptr<ID3D11InputLayout> portalLayout_;
    winrt::com_ptr<ID3D11Buffer> portalCb_;

    // Fire / Ember Burn pipeline
    winrt::com_ptr<ID3D11VertexShader> fireVs_;
    winrt::com_ptr<ID3D11PixelShader> firePs_;
    winrt::com_ptr<ID3D11InputLayout> fireLayout_;
    winrt::com_ptr<ID3D11Buffer> fireCb_;

    // Elastic Morph pipeline
    winrt::com_ptr<ID3D11VertexShader> morphVs_;
    winrt::com_ptr<ID3D11PixelShader> morphPs_;
    winrt::com_ptr<ID3D11InputLayout> morphLayout_;
    winrt::com_ptr<ID3D11Buffer> morphCb_;
};

} // namespace winvfx
