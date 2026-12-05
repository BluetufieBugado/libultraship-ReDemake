// ReDemake post-process (color grading) for the DirectX 11 backend.
// This file is included by gfx_direct3d11.cpp, inside "namespace Fast". Do not compile it on its own.

static const char* kPostHlsl = R"(
cbuffer PostCB : register(b3) {
    float uContrast;
    float uSaturation;
    float uWarmth;
    float uPad;
};
Texture2D<float4> uTex : register(t0);

float4 VSMain(uint id : SV_VertexID) : SV_Position {
    // One big triangle that covers the whole screen, no vertex buffer needed.
    float2 p = float2((id == 1) ? 3.0 : -1.0, (id == 2) ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

float4 PSMain(float4 pos : SV_Position) : SV_Target {
    // 1:1 pixel copy (same size), so the orientation stays exactly as the game made it.
    float3 c = uTex.Load(int3((int2)pos.xy, 0)).rgb;
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(float3(luma, luma, luma), c, uSaturation);
    c = (c - 0.5) * uContrast + 0.5;
    float l = saturate(dot(c, float3(0.2126, 0.7152, 0.0722)));
    c.r += uWarmth * (0.08 * l - 0.03 * (1.0 - l));
    c.g += uWarmth * (0.02 * l);
    c.b += uWarmth * (-0.08 * l + 0.05 * (1.0 - l));
    return float4(saturate(c), 1.0);
}

// ---- Bloom ----
cbuffer BloomCB : register(b4) {
    float4 uA; // xy = 1 / render target size, zw = step (source texel size, or the blur direction)
    float4 uB; // x = threshold (bright pass) or intensity (composite)
};
SamplerState uSmp : register(s0);

float4 PSBright(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * uA.xy;
    float2 o = uA.zw;
    float3 c = uTex.SampleLevel(uSmp, uv + o * float2(-1.0, -1.0), 0).rgb;
    c += uTex.SampleLevel(uSmp, uv + o * float2(1.0, -1.0), 0).rgb;
    c += uTex.SampleLevel(uSmp, uv + o * float2(-1.0, 1.0), 0).rgb;
    c += uTex.SampleLevel(uSmp, uv + o * float2(1.0, 1.0), 0).rgb;
    c *= 0.25;
    float peak = max(c.r, max(c.g, c.b));
    float k = saturate((peak - uB.x) / max(1.0 - uB.x, 0.01));
    return float4(c * k, 1.0);
}

float4 PSBlur(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * uA.xy;
    float2 s = uA.zw;
    float3 c = uTex.SampleLevel(uSmp, uv, 0).rgb * 0.2270270270;
    c += (uTex.SampleLevel(uSmp, uv + s * 1.3846153846, 0).rgb + uTex.SampleLevel(uSmp, uv - s * 1.3846153846, 0).rgb) * 0.3162162162;
    c += (uTex.SampleLevel(uSmp, uv + s * 3.2307692308, 0).rgb + uTex.SampleLevel(uSmp, uv - s * 3.2307692308, 0).rgb) * 0.0702702703;
    return float4(c, 1.0);
}

float4 PSComposite(float4 pos : SV_Position) : SV_Target {
    float2 uv = pos.xy * uA.xy;
    return float4(uTex.SampleLevel(uSmp, uv, 0).rgb * uB.x, 0.0);
}

// ---- Depth debug (Phase 2 test): shows the game's depth buffer as grey levels ----
Texture2D<float> uDepth : register(t1);

cbuffer DepthDbgCB : register(b5) {
    float4 uDbgA; // x = M22, y = M32, z = M23 of the projection, w = 1 when a projection is available
    float4 uDbgB; // x = band size in game units
};

float4 PSDepth(float4 pos : SV_Position) : SV_Target {
    float d = uDepth.Load(int3((int2)pos.xy, 0));
    if (uDbgA.w < 0.5) {
        // No projection known: plain grey levels on a log scale (dark = near, bright = far).
        float g = saturate(-log2(max(1.0 - d, 0.000001)) / 20.0);
        return float4(g, g, g, 1.0);
    }
    // Undo the projection: depth -> distance from the camera in game units.
    float ndc = d * 2.0 - 1.0;
    float den = ndc * uDbgA.z - uDbgA.x;
    if (abs(den) < 0.0000001) {
        den = 0.0000001;
    }
    float dist = abs(uDbgA.y / den);
    // Brightness ramps up every band; the colour changes every 10 bands.
    float ramp = 0.15 + 0.85 * frac(dist / uDbgB.x);
    int k = (int)fmod(floor(dist / (uDbgB.x * 10.0)), 3.0);
    float3 tint = float3(1.0, 0.35, 0.35);
    if (k == 1) {
        tint = float3(0.35, 1.0, 0.35);
    }
    if (k == 2) {
        tint = float3(0.4, 0.55, 1.0);
    }
    return float4(tint * ramp, 1.0);
}

// ---- Point lights (Phase 2): warm light around torches and Navi, rebuilt from the depth buffer ----
cbuffer LightsCB : register(b6) {
    float4 uLA;      // x = M22, y = M32, z = M23 of the projection
    float4 uLB;      // x = 1 / horizontal scale, y = 1 / vertical scale, z = 1 / width, w = 1 / height
    float4 uLC;      // x = intensity, y = number of lights
    float4 uLPos[8]; // xyz = light position in camera space, w = radius
    float4 uLCol[8]; // rgb = light colour
    float4 uLD;      // x = shadow steps, y = shadow bias, z = shadow thickness (game units), w = shadow strength (0 = off)
    float4 uLE;      // xyz = direction from the scene toward the sun or moon (camera space), w = 1 when there is one
    float4 uLF;      // x = sun shadow reach (game units), y = sun shadow strength (0 = off), z = extra samples (0 to 3)
    float4 uLG;      // rgb = colour of the sun or moon light (0 to 1), w = distance (game units) where the shadow has faded out
};

// ---- Shadow test (Phase 3a): walks from a pixel toward a light through the depth buffer ----
// Returns 1 when the light reaches the pixel and 0 when something in the depth buffer blocks the way.
// p and way are in camera space: the walk goes from p to p + way. pix is the pixel position (used only to vary the
// start of the walk per pixel).
// offFrac returns the share of the walk that could not be checked because it left the screen or went behind the camera.
float ShadowWalkEx(float3 p, float3 way, float2 pix, out float offFrac) {
    int steps = (int)uLD.x;
    float jitter = frac(52.9829189 * frac(dot(pix, float2(0.06711056, 0.00583715))));
    float result = 1.0;
    float offCount = 0.0;
    [loop]
    for (int k = 0; k < 32; k++) {
        if (k >= steps) {
            break;
        }
        float f = ((float)k + 0.2 + 0.6 * jitter) / (float)steps;
        float3 s = p + way * f;
        float sDist = -s.z;
        if (sDist < 10.0) {
            offCount += 1.0;
            continue;
        }
        float sw = abs(uLA.z) * sDist;
        float sx = s.x / (sw * uLB.x);
        float sy = s.y / (sw * uLB.y);
        float2 suv = float2((sx + 1.0) * 0.5, (1.0 - sy) * 0.5);
        if (suv.x < 0.0 || suv.x >= 1.0 || suv.y < 0.0 || suv.y >= 1.0) {
            offCount += 1.0;
            continue;
        }
        int2 ip = int2(suv.x / uLB.z, suv.y / uLB.w);
        float sd = uDepth.Load(int3(ip, 0));
        if (sd >= 0.99999) {
            continue;
        }
        float sndc = sd * 2.0 - 1.0;
        float sden = sndc * uLA.z - uLA.x;
        if (abs(sden) < 0.0000001) {
            sden = 0.0000001;
        }
        float sceneDist = abs(uLA.y / sden);
        float gap = sDist - sceneDist;
        if (gap > uLD.y && gap < uLD.z) {
            result = 0.0;
            break;
        }
    }
    offFrac = offCount / max((float)steps, 1.0);
    return result;
}

float ShadowWalk(float3 p, float3 way, float2 pix) {
    float unusedOff;
    return ShadowWalkEx(p, way, pix, unusedOff);
}

// Point light: walks from the pixel to the light.
float ShadowFactor(float3 p, float3 lpos, float2 pix) {
    return ShadowWalk(p, lpos - p, pix);
}

// Sun or moon: walks from the pixel along the direction of the light, for a fixed reach.
float DirShadowFactor(float3 p, float3 dir, float2 pix) {
    return ShadowWalk(p, dir * uLF.x, pix);
}

float4 PSLights(float4 pos : SV_Position) : SV_Target {
    float d = uDepth.Load(int3((int2)pos.xy, 0));
    if (d >= 0.99999) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float ndcZ = d * 2.0 - 1.0;
    float den = ndcZ * uLA.z - uLA.x;
    if (abs(den) < 0.0000001) {
        den = 0.0000001;
    }
    float dist = abs(uLA.y / den);
    float w = abs(uLA.z) * dist;
    float ndcX = (pos.x + 0.5) * uLB.z * 2.0 - 1.0;
    float ndcY = 1.0 - (pos.y + 0.5) * uLB.w * 2.0;
    float3 p = float3(ndcX * w * uLB.x, ndcY * w * uLB.y, -dist);
    float3 sum = float3(0.0, 0.0, 0.0);
    [loop]
    for (int i = 0; i < 8; i++) {
        if (i < (int)uLC.y) {
            float3 dv = p - uLPos[i].xyz;
            float r = uLPos[i].w;
            float t = saturate(1.0 - dot(dv, dv) / (r * r));
            float shade = 1.0;
            if (uLD.w > 0.0 && t > 0.0) {
                shade = lerp(1.0, ShadowFactor(p, uLPos[i].xyz, pos.xy), uLD.w);
            }
            sum += uLCol[i].rgb * (t * t * shade);
        }
    }
    return float4(sum * uLC.x, 0.0);
}

// Sun and moon shadow on the real image. The output is how much of each colour channel to take away: the blend state
// does image = image * (1 - output), so 0 leaves the pixel alone.
float4 PSSunShadow(float4 pos : SV_Position) : SV_Target {
    float d = uDepth.Load(int3((int2)pos.xy, 0));
    if (d >= 0.99999) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float ndcZ = d * 2.0 - 1.0;
    float den = ndcZ * uLA.z - uLA.x;
    if (abs(den) < 0.0000001) {
        den = 0.0000001;
    }
    float dist = abs(uLA.y / den);
    // Full strength up to 60% of the fade distance, then fades to nothing (far pixels have a noisy depth).
    float fade = saturate((uLG.w - dist) / (uLG.w * 0.4));
    if (fade <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float w = abs(uLA.z) * dist;
    float ndcX = (pos.x + 0.5) * uLB.z * 2.0 - 1.0;
    float ndcY = 1.0 - (pos.y + 0.5) * uLB.w * 2.0;
    float3 p = float3(ndcX * w * uLB.x, ndcY * w * uLB.y, -dist);
    float reach = DirShadowFactor(p, uLE.xyz, pos.xy);
    int extra = min((int)uLF.z, 3);
    // Extra walks with a different start per pixel, averaged: this takes away the dotted look of the shadow edge.
    [loop]
    for (int e = 0; e < 3; e++) {
        if (e >= extra) {
            break;
        }
        reach += DirShadowFactor(p, uLE.xyz, pos.xy + float2(13.37, 7.77) * (float)(e + 1));
    }
    reach = reach / (1.0 + (float)extra);
    float blocked = (1.0 - reach) * uLF.y * fade;
    // Shadow colour: a cool dark tone, tinted by the colour of the light (warm sun gives a bluer shadow, the bluish
    // moon a darker blue one). A dim light gives a weaker shadow.
    float peak = max(uLG.r, max(uLG.g, uLG.b));
    float3 lightTone = uLG.rgb / max(peak, 0.001);
    float3 tint = float3(0.50, 0.55, 0.75) * (0.6 + 0.4 * lightTone);
    float amount = sqrt(saturate(peak));
    return float4((1.0 - tint) * (blocked * amount), 0.0);
}

// Shows the light that reaches each pixel as grey (white = full light) and the light that is blocked as red.
float4 PSShadowMask(float4 pos : SV_Position) : SV_Target {
    float d = uDepth.Load(int3((int2)pos.xy, 0));
    if (d >= 0.99999) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    float ndcZ = d * 2.0 - 1.0;
    float den = ndcZ * uLA.z - uLA.x;
    if (abs(den) < 0.0000001) {
        den = 0.0000001;
    }
    float dist = abs(uLA.y / den);
    float w = abs(uLA.z) * dist;
    float ndcX = pos.x * uLB.z * 2.0 - 1.0;
    float ndcY = 1.0 - pos.y * uLB.w * 2.0;
    float3 p = float3(ndcX * w * uLB.x, ndcY * w * uLB.y, -dist);
    if (uLE.w > 0.0 && uLF.y > 0.0) {
        // Sun and moon test: the mask shows only this light. White = the light reaches the pixel, red = blocked.
        // Diagnostics for the shadow changing with the camera: blue = too far from the camera (the real shadow fades
        // out from here), yellow = a good part of the walk left the screen, so it was not fully checked.
        float sunOff = 0.0;
        float sunReach = ShadowWalkEx(p, uLE.xyz * uLF.x, pos.xy, sunOff);
        if (sunReach < 0.5) {
            return float4(1.0, 0.0, 0.0, 1.0);
        }
        if (dist > uLG.w * 0.6) {
            return float4(0.35, 0.35, 1.0, 1.0);
        }
        if (sunOff > 0.25) {
            return float4(1.0, 1.0, 0.2, 1.0);
        }
        return float4(1.0, 1.0, 1.0, 1.0);
    }
    float reach = 0.0;
    float total = 0.0;
    [loop]
    for (int i = 0; i < 8; i++) {
        if (i >= (int)uLC.y) {
            break;
        }
        float3 dv = p - uLPos[i].xyz;
        float r = uLPos[i].w;
        float t = saturate(1.0 - dot(dv, dv) / (r * r));
        t = t * t;
        if (t > 0.0) {
            reach += t * ShadowFactor(p, uLPos[i].xyz, pos.xy);
            total += t;
        }
    }
    reach = saturate(reach);
    float blocked = saturate(max(total - reach, 0.0));
    return float4(saturate(reach + blocked), reach, reach, 1.0);
}
)";

static int PostClampInt(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

bool GfxRenderingAPIDX11::InitPostProcess() {
    const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL2;
    ComPtr<ID3DBlob> vsBlob, psBlob, err;

    HRESULT hr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, "VSMain", "vs_4_0", flags, 0,
                             vsBlob.GetAddressOf(), err.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
        SPDLOG_ERROR("ReDemake post-process (DX11): vertex shader failed to compile: {}",
                     err ? (const char*)err->GetBufferPointer() : "unknown");
        return false;
    }
    hr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, "PSMain", "ps_4_0", flags, 0,
                     psBlob.GetAddressOf(), err.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
        SPDLOG_ERROR("ReDemake post-process (DX11): pixel shader failed to compile: {}",
                     err ? (const char*)err->GetBufferPointer() : "unknown");
        return false;
    }
    if (FAILED(mDevice->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr,
                                           mPostVs.GetAddressOf())) ||
        FAILED(mDevice->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr,
                                          mPostPs.GetAddressOf()))) {
        SPDLOG_ERROR("ReDemake post-process (DX11): failed to create shader objects");
        return false;
    }

    D3D11_BUFFER_DESC cbDesc;
    ZeroMemory(&cbDesc, sizeof(cbDesc));
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.ByteWidth = 16;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(mDevice->CreateBuffer(&cbDesc, nullptr, mPostCb.GetAddressOf()))) {
        SPDLOG_ERROR("ReDemake post-process (DX11): failed to create constant buffer");
        return false;
    }

    D3D11_RASTERIZER_DESC rsDesc;
    ZeroMemory(&rsDesc, sizeof(rsDesc));
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = false;
    rsDesc.ScissorEnable = false;

    D3D11_BLEND_DESC bsDesc;
    ZeroMemory(&bsDesc, sizeof(bsDesc));
    bsDesc.RenderTarget[0].BlendEnable = FALSE;
    bsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

    D3D11_DEPTH_STENCIL_DESC dsDesc;
    ZeroMemory(&dsDesc, sizeof(dsDesc));
    dsDesc.DepthEnable = FALSE;
    dsDesc.StencilEnable = FALSE;

    if (FAILED(mDevice->CreateRasterizerState(&rsDesc, mPostRaster.GetAddressOf())) ||
        FAILED(mDevice->CreateBlendState(&bsDesc, mPostBlend.GetAddressOf())) ||
        FAILED(mDevice->CreateDepthStencilState(&dsDesc, mPostDepth.GetAddressOf()))) {
        SPDLOG_ERROR("ReDemake post-process (DX11): failed to create state objects");
        return false;
    }
    return true;
}

bool GfxRenderingAPIDX11::InitBloom() {
    const UINT flags = D3DCOMPILE_OPTIMIZATION_LEVEL2;
    const char* entries[3] = { "PSBright", "PSBlur", "PSComposite" };
    ComPtr<ID3D11PixelShader>* targets[3] = { &mBloomPsBright, &mBloomPsBlur, &mBloomPsComp };
    for (int i = 0; i < 3; i++) {
        ComPtr<ID3DBlob> blob, err;
        HRESULT hr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, entries[i], "ps_4_0", flags,
                                 0, blob.GetAddressOf(), err.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            SPDLOG_ERROR("ReDemake bloom (DX11): {} failed to compile: {}", entries[i],
                         err ? (const char*)err->GetBufferPointer() : "unknown");
            return false;
        }
        if (FAILED(mDevice->CreatePixelShader(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr,
                                              targets[i]->GetAddressOf()))) {
            SPDLOG_ERROR("ReDemake bloom (DX11): failed to create {}", entries[i]);
            return false;
        }
    }

    D3D11_BUFFER_DESC cbDesc;
    ZeroMemory(&cbDesc, sizeof(cbDesc));
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.ByteWidth = 32;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    D3D11_SAMPLER_DESC sd;
    ZeroMemory(&sd, sizeof(sd));
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxLOD = D3D11_FLOAT32_MAX;

    // Additive blending: result = destination + source (the alpha channel stays as it was).
    D3D11_BLEND_DESC bd;
    ZeroMemory(&bd, sizeof(bd));
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;

    if (FAILED(mDevice->CreateBuffer(&cbDesc, nullptr, mBloomCb.GetAddressOf())) ||
        FAILED(mDevice->CreateSamplerState(&sd, mBloomSampler.GetAddressOf())) ||
        FAILED(mDevice->CreateBlendState(&bd, mBloomAddBlend.GetAddressOf()))) {
        SPDLOG_ERROR("ReDemake bloom (DX11): failed to create buffer, sampler or blend state");
        return false;
    }
    return true;
}

// Runs after the color grading draw, so the vertex shader, topology, rasterizer and depth state of the grading pass
// are still set. ApplyPostProcess restores the game's own state afterwards.
void GfxRenderingAPIDX11::DrawBloom(uint32_t width, uint32_t height, float threshold, float intensity) {
    if (!mBloomInitTried) {
        mBloomInitTried = true;
        mBloomReady = InitBloom();
        SPDLOG_INFO("ReDemake bloom (DX11): shader init {}", mBloomReady ? "OK" : "FAILED");
    }
    if (!mBloomReady) {
        return;
    }

    const uint32_t qw = (width / 4) > 1 ? (width / 4) : 1;
    const uint32_t qh = (height / 4) > 1 ? (height / 4) : 1;
    if (mBloomWidth != qw || mBloomHeight != qh || mBloomSrv[0].Get() == nullptr) {
        D3D11_TEXTURE2D_DESC td;
        ZeroMemory(&td, sizeof(td));
        td.Width = qw;
        td.Height = qh;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        for (int i = 0; i < 2; i++) {
            if (FAILED(mDevice->CreateTexture2D(&td, nullptr, mBloomTex[i].ReleaseAndGetAddressOf())) ||
                FAILED(mDevice->CreateShaderResourceView(mBloomTex[i].Get(), nullptr,
                                                         mBloomSrv[i].ReleaseAndGetAddressOf())) ||
                FAILED(mDevice->CreateRenderTargetView(mBloomTex[i].Get(), nullptr,
                                                       mBloomRtv[i].ReleaseAndGetAddressOf()))) {
                SPDLOG_ERROR("ReDemake bloom (DX11): failed to create textures {}x{}", qw, qh);
                mBloomSrv[0].Reset();
                return;
            }
        }
        mBloomWidth = qw;
        mBloomHeight = qh;
        SPDLOG_INFO("ReDemake bloom (DX11): working textures {}x{}", qw, qh);
    }

    ID3D11Buffer* cbs[1] = { mBloomCb.Get() };
    mContext->PSSetConstantBuffers(4, 1, cbs);
    ID3D11SamplerState* samplers[1] = { mBloomSampler.Get() };
    mContext->PSSetSamplers(0, 1, samplers);

    // One full-screen draw: reads "src", writes "dst" (size dstW x dstH). "step" and "param" go to the shader.
    auto pass = [&](ID3D11PixelShader* ps, ID3D11ShaderResourceView* src, ID3D11RenderTargetView* dst, uint32_t dstW,
                    uint32_t dstH, float stepX, float stepY, float param) {
        ID3D11ShaderResourceView* none[1] = { nullptr };
        mContext->PSSetShaderResources(0, 1, none);
        ID3D11RenderTargetView* rtvs[1] = { dst };
        mContext->OMSetRenderTargets(1, rtvs, nullptr);
        D3D11_VIEWPORT vp;
        vp.TopLeftX = 0.0f;
        vp.TopLeftY = 0.0f;
        vp.Width = (float)dstW;
        vp.Height = (float)dstH;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        mContext->RSSetViewports(1, &vp);
        D3D11_MAPPED_SUBRESOURCE ms;
        ZeroMemory(&ms, sizeof(ms));
        if (FAILED(mContext->Map(mBloomCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
            return;
        }
        float data[8] = { 1.0f / (float)dstW, 1.0f / (float)dstH, stepX, stepY, param, 0.0f, 0.0f, 0.0f };
        memcpy(ms.pData, data, sizeof(data));
        mContext->Unmap(mBloomCb.Get(), 0);
        mContext->PSSetShader(ps, nullptr, 0);
        ID3D11ShaderResourceView* srvs[1] = { src };
        mContext->PSSetShaderResources(0, 1, srvs);
        mContext->Draw(3, 0);
    };

    // 1) Keep only the bright parts, shrunk to a quarter of the size.
    pass(mBloomPsBright.Get(), mPostSrv.Get(), mBloomRtv[0].Get(), qw, qh, 1.0f / (float)width, 1.0f / (float)height,
         threshold);
    // 2) Blur: horizontal then vertical, twice.
    for (int i = 0; i < 2; i++) {
        pass(mBloomPsBlur.Get(), mBloomSrv[0].Get(), mBloomRtv[1].Get(), qw, qh, 1.0f / (float)qw, 0.0f, 0.0f);
        pass(mBloomPsBlur.Get(), mBloomSrv[1].Get(), mBloomRtv[0].Get(), qw, qh, 0.0f, 1.0f / (float)qh, 0.0f);
    }
    // 3) Add the glow on top of the graded image.
    const float noBlendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    mContext->OMSetBlendState(mBloomAddBlend.Get(), noBlendFactor, 0xFFFFFFFF);
    pass(mBloomPsComp.Get(), mBloomSrv[0].Get(), mPostRtv.Get(), width, height, 0.0f, 0.0f, intensity);

    static bool sLoggedBloom = false;
    if (!sLoggedBloom) {
        sLoggedBloom = true;
        SPDLOG_INFO("ReDemake bloom (DX11): drawing (threshold {}, intensity {})", threshold, intensity);
    }
}

#include <functional>

// Filled by the interpreter (interpreter.cpp): the perspective projection matrices loaded during the frame.
extern float gReDemakeProj[8][16];
extern int gReDemakeProjCount;

// Set by this backend, called by the interpreter when the HUD starts (see interpreter.cpp).
extern std::function<bool(int)> gReDemakeLightsHook;
extern bool gReDemakeLightsApplied;

// Filled by the game (z_actor.c) once per frame: point lights in camera space (see interpreter.cpp).
extern "C" float gReDemakeLightData[8][8];
extern "C" int gReDemakeLightCount;

// Scene collision mesh in world space, sent by the game (z_actor.c) when the scene changes: 9 floats per triangle.
// The game and this backend run on the same thread, so no lock is needed.
static std::vector<float> sColTris;
static unsigned int sColVersion = 0;

extern "C" void gReDemakeSetColMesh(const float* xyz, int triCount) {
    if (xyz == nullptr || triCount <= 0) {
        sColTris.clear();
    } else {
        sColTris.assign(xyz, xyz + (size_t)triCount * 9);
    }
    sColVersion++;
}

static Microsoft::WRL::ComPtr<ID3D11Buffer> sLightsCb;
static Microsoft::WRL::ComPtr<ID3D11PixelShader> sLightsPs;
static Microsoft::WRL::ComPtr<ID3D11BlendState> sLightsBlend;
static Microsoft::WRL::ComPtr<ID3D11PixelShader> sSunPs;
static Microsoft::WRL::ComPtr<ID3D11BlendState> sSunBlend;
static bool sLightsTried = false;
static Microsoft::WRL::ComPtr<ID3D11Buffer> sDepthDbgCb;
static Microsoft::WRL::ComPtr<ID3D11PixelShader> sDepthDbgPs;
static bool sDepthDbgTried = false;
static Microsoft::WRL::ComPtr<ID3D11PixelShader> sShadowMaskPs;
static bool sShadowMaskTried = false;

// Fills the LightsCB constant buffer (23 float4, zeroed by the caller) from this frame's projection and lights.
static bool ReDemakeBuildLightsCb(float* lightCb, uint32_t width, uint32_t height, float* outIntensity,
                                  float* outRange, int* outCount) {
    auto cvars = Ship::Context::GetRawInstance()->GetConsoleVariables();
    const float* lpm = gReDemakeProj[0];
    const float aspect = (float)width / (float)height;
    // The interpreter widens the picture by (4/3) / aspect in x, so the real horizontal scale is:
    const float scaleX = lpm[0] * (4.0f / 3.0f) / aspect;
    const float scaleY = lpm[5];
    if (fabsf(scaleX) <= 0.000001f || fabsf(scaleY) <= 0.000001f) {
        return false;
    }
    const float lightIntensity =
        PostClampInt(cvars->GetInteger("gEnhancements.RemakeLightsIntensity", 100), 0, 300) / 100.0f;
    const float lightRange = PostClampInt(cvars->GetInteger("gEnhancements.RemakeLightsRange", 200), 50, 500) / 100.0f;
    int lightCount = gReDemakeLightCount;
    if (lightCount > 8) {
        lightCount = 8;
    }
    lightCb[0] = lpm[10]; // M22
    lightCb[1] = lpm[14]; // M32
    lightCb[2] = lpm[11]; // M23
    lightCb[4] = 1.0f / scaleX;
    lightCb[5] = 1.0f / scaleY;
    lightCb[6] = 1.0f / (float)width;
    lightCb[7] = 1.0f / (float)height;
    lightCb[8] = lightIntensity;
    // The game sends point lights (type 0) and directional lights (type 1, in slot [7]) in the same list. Points go to
    // the point arrays; of the directional ones, the brightest is the sun or the moon.
    int pointCount = 0;
    int sunIndex = -1;
    float sunBrightness = 0.0f;
    for (int i = 0; i < lightCount; i++) {
        const float* ld = gReDemakeLightData[i];
        if (ld[7] > 0.5f) {
            const float brightness = ld[4] + ld[5] + ld[6];
            if (brightness > sunBrightness) {
                sunBrightness = brightness;
                sunIndex = i;
            }
            continue;
        }
        float* posOut = &lightCb[12 + pointCount * 4];
        float* colOut = &lightCb[12 + 32 + pointCount * 4];
        posOut[0] = ld[0];
        posOut[1] = ld[1];
        posOut[2] = ld[2];
        posOut[3] = ld[3] * lightRange;
        colOut[0] = ld[4];
        colOut[1] = ld[5];
        colOut[2] = ld[6];
        pointCount++;
    }
    lightCb[9] = (float)pointCount;
    lightCb[76] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeShadowSteps", 12), 4, 32);
    lightCb[77] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeShadowBias", 6), 0, 50);
    lightCb[78] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeShadowThickness", 60), 10, 300);
    const bool shadowsOn = cvars->GetInteger("gEnhancements.RemakeShadows", 0) != 0;
    lightCb[79] =
        shadowsOn ? (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeShadowStrength", 100), 0, 100) / 100.0f
                  : 0.0f;
    // Sun and moon (test): direction toward the light and how far to look for things that block it.
    const bool sunOn = cvars->GetInteger("gEnhancements.RemakeSunShadows", 0) != 0 && sunIndex >= 0;
    if (sunOn) {
        const float flip = cvars->GetInteger("gEnhancements.RemakeSunFlip", 0) != 0 ? -1.0f : 1.0f;
        const float* sd = gReDemakeLightData[sunIndex];
        lightCb[80] = sd[0] * flip;
        lightCb[81] = sd[1] * flip;
        lightCb[82] = sd[2] * flip;
        lightCb[83] = 1.0f;
        lightCb[84] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeSunReach", 400), 100, 2000);
        lightCb[85] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeSunStrength", 70), 0, 100) / 100.0f;
        lightCb[86] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeSunSoft", 1), 0, 3);
        lightCb[88] = sd[4];
        lightCb[89] = sd[5];
        lightCb[90] = sd[6];
        lightCb[91] = (float)PostClampInt(cvars->GetInteger("gEnhancements.RemakeSunFade", 2500), 500, 8000);
    }
    static int sSunLogged = -1;
    if ((int)sunOn != sSunLogged) {
        sSunLogged = (int)sunOn;
        SPDLOG_INFO("ReDemake sun shadows (DX11): {} (direction in camera space {:.2f}, {:.2f}, {:.2f}, reach {})",
                    sunOn ? "ON" : "off", lightCb[80], lightCb[81], lightCb[82], lightCb[84]);
    }
    static int sShadowsLogged = -1;
    if ((int)shadowsOn != sShadowsLogged) {
        sShadowsLogged = (int)shadowsOn;
        SPDLOG_INFO("ReDemake shadows (DX11): {} (steps {}, bias {}, thickness {}, strength {})",
                    shadowsOn ? "ON" : "off", lightCb[76], lightCb[77], lightCb[78], lightCb[79]);
    }
    *outIntensity = lightIntensity;
    *outRange = lightRange;
    *outCount = pointCount;
    return true;
}

void* GfxRenderingAPIDX11::ApplyPostProcess(int fb_id) {
    void* original = GetFramebufferTextureId(fb_id);

    auto cvars = Ship::Context::GetRawInstance()->GetConsoleVariables();
    static bool sLoggedReached = false;
    if (!sLoggedReached) {
        sLoggedReached = true;
        SPDLOG_INFO("ReDemake post-process: reached on the DirectX 11 backend (RemakePostFx={})",
                    cvars->GetInteger("gEnhancements.RemakePostFx", 0));
    }
    if (cvars->GetInteger("gEnhancements.RemakePostFx", 0) == 0) {
        return original;
    }
    if (fb_id <= 0 || fb_id >= (int)mFrameBuffers.size()) {
        return original;
    }
    const FramebufferDX11& srcFb = mFrameBuffers[fb_id];
    const TextureData& srcTex = mTextures[srcFb.texture_id];
    const uint32_t width = srcTex.width;
    const uint32_t height = srcTex.height;
    // With MSAA the game image has no shader view, so the effect is skipped (same limit as OpenGL).
    if (width == 0 || height == 0 || srcFb.msaa_level > 1 || srcTex.resource_view.Get() == nullptr) {
        return original;
    }

    if (!mPostInitTried) {
        mPostInitTried = true;
        mPostReady = InitPostProcess();
        SPDLOG_INFO("ReDemake post-process (DX11): shader init {}", mPostReady ? "OK" : "FAILED");
    }
    if (!mPostReady) {
        return original;
    }

    // Compiles the lights shader and creates its blend state and constant buffer (once).
    auto ensureLights = [this]() -> bool {
        if (!sLightsTried) {
            sLightsTried = true;
            ComPtr<ID3DBlob> lBlob, lErr;
            HRESULT lHr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, "PSLights", "ps_4_0",
                                      D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, lBlob.GetAddressOf(),
                                      lErr.ReleaseAndGetAddressOf());
            bool lOk = SUCCEEDED(lHr) &&
                       SUCCEEDED(mDevice->CreatePixelShader(lBlob->GetBufferPointer(), lBlob->GetBufferSize(), nullptr,
                                                            sLightsPs.GetAddressOf()));
            if (!lOk) {
                SPDLOG_ERROR("ReDemake lights (DX11): shader failed: {}",
                             lErr ? (const char*)lErr->GetBufferPointer() : "unknown");
            }
            D3D11_BLEND_DESC lbd;
            ZeroMemory(&lbd, sizeof(lbd));
            lbd.RenderTarget[0].BlendEnable = TRUE;
            lbd.RenderTarget[0].SrcBlend = D3D11_BLEND_DEST_COLOR;
            lbd.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
            lbd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
            lbd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
            lbd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
            lbd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
            lbd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            D3D11_BUFFER_DESC lcb;
            ZeroMemory(&lcb, sizeof(lcb));
            lcb.Usage = D3D11_USAGE_DYNAMIC;
            lcb.ByteWidth = 23 * 16;
            lcb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            lcb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (lOk && (FAILED(mDevice->CreateBlendState(&lbd, sLightsBlend.GetAddressOf())) ||
                        FAILED(mDevice->CreateBuffer(&lcb, nullptr, sLightsCb.GetAddressOf())))) {
                SPDLOG_ERROR("ReDemake lights (DX11): failed to create blend state or constant buffer");
                sLightsPs.Reset();
            }
            if (sLightsPs.Get() != nullptr) {
                SPDLOG_INFO("ReDemake lights (DX11): shader init OK");
                // Sun and moon shadow pass (its own shader and a blend state that takes light away instead of adding).
                // If this fails only the sun shadow is lost, the lights keep working.
                ComPtr<ID3DBlob> sunBlob, sunErr;
                HRESULT sunHr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, "PSSunShadow",
                                            "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, sunBlob.GetAddressOf(),
                                            sunErr.ReleaseAndGetAddressOf());
                D3D11_BLEND_DESC sunBd = lbd;
                sunBd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_REV_SUBTRACT;
                if (FAILED(sunHr) ||
                    FAILED(mDevice->CreatePixelShader(sunBlob->GetBufferPointer(), sunBlob->GetBufferSize(), nullptr,
                                                      sSunPs.GetAddressOf())) ||
                    FAILED(mDevice->CreateBlendState(&sunBd, sSunBlend.GetAddressOf()))) {
                    SPDLOG_ERROR("ReDemake sun shadows (DX11): shader failed: {}",
                                 sunErr ? (const char*)sunErr->GetBufferPointer() : "unknown");
                    sSunPs.Reset();
                    sSunBlend.Reset();
                } else {
                    SPDLOG_INFO("ReDemake sun shadows (DX11): shader init OK");
                }
            }
        }
        return sLightsPs.Get() != nullptr && sLightsCb.Get() != nullptr && sLightsBlend.Get() != nullptr;
    };

    // Compiles the shadow mask test shader (once).
    auto ensureShadowMask = [this]() -> bool {
        if (!sShadowMaskTried) {
            sShadowMaskTried = true;
            ComPtr<ID3DBlob> mskBlob, mskErr;
            HRESULT mskHr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, "PSShadowMask",
                                        "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, mskBlob.GetAddressOf(),
                                        mskErr.ReleaseAndGetAddressOf());
            if (FAILED(mskHr) ||
                FAILED(mDevice->CreatePixelShader(mskBlob->GetBufferPointer(), mskBlob->GetBufferSize(), nullptr,
                                                  sShadowMaskPs.GetAddressOf()))) {
                SPDLOG_ERROR("ReDemake shadow mask (DX11): shader failed: {}",
                             mskErr ? (const char*)mskErr->GetBufferPointer() : "unknown");
                sShadowMaskPs.Reset();
            } else {
                SPDLOG_INFO("ReDemake shadow mask (DX11): shader init OK");
            }
        }
        return sShadowMaskPs.Get() != nullptr;
    };

    // Hook called by the interpreter when the 3D world is finished and the HUD is about to be drawn: applies the point
    // lights straight onto the game image (only the world is in it at that moment), so the HUD is not brightened.
    if (!gReDemakeLightsHook) {
        gReDemakeLightsHook = [this, ensureLights](int hookFbId) -> bool {
            auto hcv = Ship::Context::GetRawInstance()->GetConsoleVariables();
            if (hcv->GetInteger("gEnhancements.RemakePostFx", 0) == 0 ||
                hcv->GetInteger("gEnhancements.RemakeLights", 0) == 0 ||
                hcv->GetInteger("gEnhancements.RemakeDepthDebug", 0) != 0 ||
                hcv->GetInteger("gEnhancements.RemakeShadowDebug", 0) != 0 || gReDemakeProjCount <= 0 ||
                gReDemakeLightCount <= 0) {
                return false;
            }
            if (hookFbId <= 0 || hookFbId >= (int)mFrameBuffers.size()) {
                return false;
            }
            const FramebufferDX11& hFb = mFrameBuffers[hookFbId];
            const TextureData& hTex = mTextures[hFb.texture_id];
            if (hFb.msaa_level > 1 || hFb.depth_stencil_srv.Get() == nullptr || hTex.width == 0 || hTex.height == 0) {
                return false;
            }
            if (!ensureLights()) {
                return false;
            }
            float hCb[23 * 4] = {};
            float hIntensity = 0.0f;
            float hRange = 0.0f;
            int hCount = 0;
            if (!ReDemakeBuildLightsCb(hCb, hTex.width, hTex.height, &hIntensity, &hRange, &hCount)) {
                return false;
            }
            D3D11_MAPPED_SUBRESOURCE hMs;
            ZeroMemory(&hMs, sizeof(hMs));
            if (FAILED(mContext->Map(sLightsCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &hMs))) {
                return false;
            }
            memcpy(hMs.pData, hCb, sizeof(hCb));
            mContext->Unmap(sLightsCb.Get(), 0);

            // Save the state we are about to change (the game is in the middle of drawing).
            ComPtr<ID3D11RenderTargetView> hPrevRtv;
            ComPtr<ID3D11DepthStencilView> hPrevDsv;
            mContext->OMGetRenderTargets(1, hPrevRtv.GetAddressOf(), hPrevDsv.GetAddressOf());
            if (hPrevRtv.Get() == nullptr) {
                return false;
            }
            UINT hNumViewports = 1;
            D3D11_VIEWPORT hPrevViewport;
            mContext->RSGetViewports(&hNumViewports, &hPrevViewport);
            ComPtr<ID3D11RasterizerState> hPrevRaster;
            mContext->RSGetState(hPrevRaster.GetAddressOf());
            ComPtr<ID3D11DepthStencilState> hPrevDepth;
            UINT hPrevStencilRef = 0;
            mContext->OMGetDepthStencilState(hPrevDepth.GetAddressOf(), &hPrevStencilRef);
            ComPtr<ID3D11BlendState> hPrevBlend;
            float hPrevBlendFactor[4] = {};
            UINT hPrevSampleMask = 0xFFFFFFFF;
            mContext->OMGetBlendState(hPrevBlend.GetAddressOf(), hPrevBlendFactor, &hPrevSampleMask);
            ComPtr<ID3D11InputLayout> hPrevLayout;
            mContext->IAGetInputLayout(hPrevLayout.GetAddressOf());
            D3D11_PRIMITIVE_TOPOLOGY hPrevTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
            mContext->IAGetPrimitiveTopology(&hPrevTopology);
            ComPtr<ID3D11VertexShader> hPrevVs;
            mContext->VSGetShader(hPrevVs.GetAddressOf(), nullptr, nullptr);
            ComPtr<ID3D11PixelShader> hPrevPs;
            mContext->PSGetShader(hPrevPs.GetAddressOf(), nullptr, nullptr);
            ComPtr<ID3D11ShaderResourceView> hPrevSrv1;
            mContext->PSGetShaderResources(1, 1, hPrevSrv1.GetAddressOf());
            ComPtr<ID3D11Buffer> hPrevCb6;
            mContext->PSGetConstantBuffers(6, 1, hPrevCb6.GetAddressOf());

            // Draw the lights onto the game image. The depth view must be unbound to read the depth as a texture.
            ID3D11RenderTargetView* hRtvs[1] = { hPrevRtv.Get() };
            mContext->OMSetRenderTargets(1, hRtvs, nullptr);
            D3D11_VIEWPORT hvp;
            hvp.TopLeftX = 0.0f;
            hvp.TopLeftY = 0.0f;
            hvp.Width = (float)hTex.width;
            hvp.Height = (float)hTex.height;
            hvp.MinDepth = 0.0f;
            hvp.MaxDepth = 1.0f;
            mContext->RSSetViewports(1, &hvp);
            mContext->RSSetState(mPostRaster.Get());
            mContext->OMSetDepthStencilState(mPostDepth.Get(), 0);
            const float hNoBlendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            mContext->OMSetBlendState(sLightsBlend.Get(), hNoBlendFactor, 0xFFFFFFFF);
            mContext->IASetInputLayout(nullptr);
            mContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            mContext->VSSetShader(mPostVs.Get(), nullptr, 0);
            mContext->PSSetShader(sLightsPs.Get(), nullptr, 0);
            ID3D11Buffer* hCbs[1] = { sLightsCb.Get() };
            mContext->PSSetConstantBuffers(6, 1, hCbs);
            ID3D11ShaderResourceView* hDepthSrv[1] = { hFb.depth_stencil_srv.Get() };
            mContext->PSSetShaderResources(1, 1, hDepthSrv);
            mContext->Draw(3, 0);
            // Sun and moon shadow: takes light away where the sun or moon is blocked (same depth and constants).
            if (hCb[83] > 0.5f && hCb[85] > 0.0f && sSunPs.Get() != nullptr && sSunBlend.Get() != nullptr) {
                mContext->OMSetBlendState(sSunBlend.Get(), hNoBlendFactor, 0xFFFFFFFF);
                mContext->PSSetShader(sSunPs.Get(), nullptr, 0);
                mContext->Draw(3, 0);
            }

            // Put everything back the way DrawTriangles expects it (the depth view is bound again last).
            mContext->PSSetShaderResources(1, 1, hPrevSrv1.GetAddressOf());
            mContext->PSSetConstantBuffers(6, 1, hPrevCb6.GetAddressOf());
            mContext->OMSetRenderTargets(1, hRtvs, hPrevDsv.Get());
            mContext->RSSetViewports(1, &hPrevViewport);
            mContext->RSSetState(hPrevRaster.Get());
            mContext->OMSetDepthStencilState(hPrevDepth.Get(), hPrevStencilRef);
            mContext->OMSetBlendState(hPrevBlend.Get(), hPrevBlendFactor, hPrevSampleMask);
            mContext->IASetInputLayout(hPrevLayout.Get());
            mContext->IASetPrimitiveTopology(hPrevTopology);
            mContext->VSSetShader(hPrevVs.Get(), nullptr, 0);
            mContext->PSSetShader(hPrevPs.Get(), nullptr, 0);
            // Forget the cached texture view of slot 1 so the next game draw binds its own again.
            mLastResourceViews[1].Reset();

            static bool sLoggedHudLights = false;
            if (!sLoggedHudLights) {
                sLoggedHudLights = true;
                SPDLOG_INFO("ReDemake lights (DX11): applied before the HUD (mid-frame), {} lights (intensity {}, "
                            "range {})",
                            hCount, hIntensity, hRange);
            }
            return true;
        };
    }

    // (Re)create the output texture when the game image size changes.
    if (mPostWidth != width || mPostHeight != height || mPostSrv.Get() == nullptr) {
        D3D11_TEXTURE2D_DESC td;
        ZeroMemory(&td, sizeof(td));
        td.Width = width;
        td.Height = height;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        if (FAILED(mDevice->CreateTexture2D(&td, nullptr, mPostTex.ReleaseAndGetAddressOf())) ||
            FAILED(mDevice->CreateShaderResourceView(mPostTex.Get(), nullptr, mPostSrv.ReleaseAndGetAddressOf())) ||
            FAILED(mDevice->CreateRenderTargetView(mPostTex.Get(), nullptr, mPostRtv.ReleaseAndGetAddressOf()))) {
            SPDLOG_ERROR("ReDemake post-process (DX11): failed to create output texture {}x{}", width, height);
            mPostSrv.Reset();
            return original;
        }
        mPostWidth = width;
        mPostHeight = height;
        SPDLOG_INFO("ReDemake post-process (DX11): output texture {}x{}", width, height);
    }

    const float contrast = PostClampInt(cvars->GetInteger("gEnhancements.RemakePostFxContrast", 110), 50, 150) / 100.0f;
    const float saturation =
        PostClampInt(cvars->GetInteger("gEnhancements.RemakePostFxSaturation", 120), 0, 200) / 100.0f;
    const float warmth = PostClampInt(cvars->GetInteger("gEnhancements.RemakePostFxWarmth", 15), -50, 50) / 100.0f;

    D3D11_MAPPED_SUBRESOURCE ms;
    ZeroMemory(&ms, sizeof(ms));
    if (FAILED(mContext->Map(mPostCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        return original;
    }
    float cbData[4] = { contrast, saturation, warmth, 0.0f };
    memcpy(ms.pData, cbData, sizeof(cbData));
    mContext->Unmap(mPostCb.Get(), 0);

    // Save the state we are about to change.
    ComPtr<ID3D11RenderTargetView> prevRtv;
    ComPtr<ID3D11DepthStencilView> prevDsv;
    mContext->OMGetRenderTargets(1, prevRtv.GetAddressOf(), prevDsv.GetAddressOf());
    UINT numViewports = 1;
    D3D11_VIEWPORT prevViewport;
    mContext->RSGetViewports(&numViewports, &prevViewport);
    UINT numScissors = 1;
    D3D11_RECT prevScissor;
    mContext->RSGetScissorRects(&numScissors, &prevScissor);
    ComPtr<ID3D11RasterizerState> prevRaster;
    mContext->RSGetState(prevRaster.GetAddressOf());
    ComPtr<ID3D11DepthStencilState> prevDepth;
    UINT prevStencilRef = 0;
    mContext->OMGetDepthStencilState(prevDepth.GetAddressOf(), &prevStencilRef);
    ComPtr<ID3D11BlendState> prevBlend;
    float prevBlendFactor[4] = {};
    UINT prevSampleMask = 0xFFFFFFFF;
    mContext->OMGetBlendState(prevBlend.GetAddressOf(), prevBlendFactor, &prevSampleMask);
    ComPtr<ID3D11InputLayout> prevLayout;
    mContext->IAGetInputLayout(prevLayout.GetAddressOf());
    D3D11_PRIMITIVE_TOPOLOGY prevTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
    mContext->IAGetPrimitiveTopology(&prevTopology);
    ComPtr<ID3D11Buffer> prevVertexBuffer;
    UINT prevStride = 0;
    UINT prevOffset = 0;
    mContext->IAGetVertexBuffers(0, 1, prevVertexBuffer.GetAddressOf(), &prevStride, &prevOffset);
    ComPtr<ID3D11VertexShader> prevVs;
    mContext->VSGetShader(prevVs.GetAddressOf(), nullptr, nullptr);
    ComPtr<ID3D11PixelShader> prevPs;
    mContext->PSGetShader(prevPs.GetAddressOf(), nullptr, nullptr);
    ComPtr<ID3D11ShaderResourceView> prevSrv0;
    mContext->PSGetShaderResources(0, 1, prevSrv0.GetAddressOf());

    // Draw the game image through the shader into our output texture.
    mContext->OMSetRenderTargets(1, mPostRtv.GetAddressOf(), nullptr);
    D3D11_VIEWPORT vp;
    vp.TopLeftX = 0.0f;
    vp.TopLeftY = 0.0f;
    vp.Width = (float)width;
    vp.Height = (float)height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    mContext->RSSetViewports(1, &vp);
    mContext->RSSetState(mPostRaster.Get());
    mContext->OMSetDepthStencilState(mPostDepth.Get(), 0);
    const float noBlendFactor[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    mContext->OMSetBlendState(mPostBlend.Get(), noBlendFactor, 0xFFFFFFFF);
    mContext->IASetInputLayout(nullptr);
    mContext->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    mContext->VSSetShader(mPostVs.Get(), nullptr, 0);
    mContext->PSSetShader(mPostPs.Get(), nullptr, 0);
    ID3D11Buffer* cbs[1] = { mPostCb.Get() };
    mContext->PSSetConstantBuffers(3, 1, cbs);
    ID3D11ShaderResourceView* srvs[1] = { srcTex.resource_view.Get() };
    mContext->PSSetShaderResources(0, 1, srvs);
    mContext->Draw(3, 0);

    const bool depthDebug = cvars->GetInteger("gEnhancements.RemakeDepthDebug", 0) != 0;
    const bool shadowMask = cvars->GetInteger("gEnhancements.RemakeShadowDebug", 0) != 0;
    if (depthDebug) {
        if (!sDepthDbgTried) {
            sDepthDbgTried = true;
            ComPtr<ID3DBlob> dbgBlob, dbgErr;
            HRESULT dbgHr = mD3dCompile(kPostHlsl, strlen(kPostHlsl), nullptr, nullptr, nullptr, "PSDepth", "ps_4_0",
                                        D3DCOMPILE_OPTIMIZATION_LEVEL2, 0, dbgBlob.GetAddressOf(),
                                        dbgErr.ReleaseAndGetAddressOf());
            if (FAILED(dbgHr) ||
                FAILED(mDevice->CreatePixelShader(dbgBlob->GetBufferPointer(), dbgBlob->GetBufferSize(), nullptr,
                                                  sDepthDbgPs.GetAddressOf()))) {
                SPDLOG_ERROR("ReDemake depth debug (DX11): shader failed: {}",
                             dbgErr ? (const char*)dbgErr->GetBufferPointer() : "unknown");
            } else {
                SPDLOG_INFO("ReDemake depth debug (DX11): shader init OK");
            }
        }
        if (sDepthDbgPs.Get() != nullptr && srcFb.depth_stencil_srv.Get() != nullptr) {
            if (sDepthDbgCb.Get() == nullptr) {
                D3D11_BUFFER_DESC dbgCbDesc;
                ZeroMemory(&dbgCbDesc, sizeof(dbgCbDesc));
                dbgCbDesc.Usage = D3D11_USAGE_DYNAMIC;
                dbgCbDesc.ByteWidth = 32;
                dbgCbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
                dbgCbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                mDevice->CreateBuffer(&dbgCbDesc, nullptr, sDepthDbgCb.GetAddressOf());
            }

            float dbgData[8] = {};
            const int projCount = gReDemakeProjCount;
            if (projCount > 0) {
                int projIdx = PostClampInt(cvars->GetInteger("gEnhancements.RemakeDepthDebugProj", 0), 0, 7);
                if (projIdx >= projCount) {
                    projIdx = projCount - 1;
                }
                const float* pm = gReDemakeProj[projIdx];
                dbgData[0] = pm[10]; // M[2][2]
                dbgData[1] = pm[14]; // M[3][2]
                dbgData[2] = pm[11]; // M[2][3]
                dbgData[3] = 1.0f;
                dbgData[4] = 100.0f; // band size in game units
            }

            static int sProjLogs = 0;
            static int sProjFrames = 0;
            if (projCount > 0 && sProjLogs < 4 && (sProjFrames++ % 300) == 0) {
                sProjLogs++;
                for (int i = 0; i < projCount; i++) {
                    const float* m = gReDemakeProj[i];
                    const float nearDist = fabsf(m[14] / (-m[11] - m[10]));
                    const float farDist = fabsf(m[14] / (m[11] - m[10]));
                    SPDLOG_INFO("ReDemake depth debug (DX11): projection {} of {}: m00={} m11={} m22={} m32={} m23={} "
                                "m33={} -> near={} far={}",
                                i, projCount, m[0], m[5], m[10], m[14], m[11], m[15], nearDist, farDist);
                }
            }
            if (projCount == 0) {
                static bool sLoggedNoProj = false;
                if (!sLoggedNoProj) {
                    sLoggedNoProj = true;
                    SPDLOG_WARN("ReDemake depth debug (DX11): no perspective projection was captured this frame");
                }
            }

            D3D11_MAPPED_SUBRESOURCE dbgMs;
            if (sDepthDbgCb.Get() != nullptr &&
                SUCCEEDED(mContext->Map(sDepthDbgCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &dbgMs))) {
                memcpy(dbgMs.pData, dbgData, sizeof(dbgData));
                mContext->Unmap(sDepthDbgCb.Get(), 0);
            }
            ID3D11Buffer* dbgCbs[1] = { sDepthDbgCb.Get() };
            mContext->PSSetConstantBuffers(5, 1, dbgCbs);

            mContext->PSSetShader(sDepthDbgPs.Get(), nullptr, 0);
            ID3D11ShaderResourceView* depthSrv[1] = { srcFb.depth_stencil_srv.Get() };
            mContext->PSSetShaderResources(1, 1, depthSrv);
            mContext->Draw(3, 0);
            ID3D11ShaderResourceView* noDepthSrv[1] = { nullptr };
            mContext->PSSetShaderResources(1, 1, noDepthSrv);
            ID3D11Buffer* noDbgCb[1] = { nullptr };
            mContext->PSSetConstantBuffers(5, 1, noDbgCb);
            static bool sLoggedDepth = false;
            if (!sLoggedDepth) {
                sLoggedDepth = true;
                SPDLOG_INFO("ReDemake depth debug (DX11): drawing depth buffer of framebuffer {}", fb_id);
            }
        } else {
            static bool sLoggedNoDepth = false;
            if (!sLoggedNoDepth) {
                sLoggedNoDepth = true;
                SPDLOG_WARN("ReDemake depth debug (DX11): no depth view available on framebuffer {}", fb_id);
            }
        }
    }

    // Phase 2: point lights. Multiplies the image by (1 + light), so lit surfaces keep their own colour.
    // Skipped when the interpreter already applied them before the HUD this frame (see gReDemakeLightsHook).
    if (!depthDebug && !gReDemakeLightsApplied && cvars->GetInteger("gEnhancements.RemakeLights", 0) != 0 &&
        gReDemakeProjCount > 0 && gReDemakeLightCount > 0 && srcFb.depth_stencil_srv.Get() != nullptr) {
        if (ensureLights()) {
            float lightCb[23 * 4] = {};
            float lightIntensity = 0.0f;
            float lightRange = 0.0f;
            int lightCount = 0;
            if (ReDemakeBuildLightsCb(lightCb, width, height, &lightIntensity, &lightRange, &lightCount)) {
                D3D11_MAPPED_SUBRESOURCE lms;
                if (SUCCEEDED(mContext->Map(sLightsCb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &lms))) {
                    memcpy(lms.pData, lightCb, sizeof(lightCb));
                    mContext->Unmap(sLightsCb.Get(), 0);
                    ID3D11Buffer* lCbs[1] = { sLightsCb.Get() };
                    mContext->PSSetConstantBuffers(6, 1, lCbs);
                    // Shadow mask test: replaces the image with the mask (no blending), otherwise the normal lights.
                    const bool useMask = shadowMask && ensureShadowMask();
                    mContext->OMSetBlendState(useMask ? mPostBlend.Get() : sLightsBlend.Get(), noBlendFactor,
                                              0xFFFFFFFF);
                    mContext->PSSetShader(useMask ? sShadowMaskPs.Get() : sLightsPs.Get(), nullptr, 0);
                    static bool sLoggedMask = false;
                    if (useMask && !sLoggedMask) {
                        sLoggedMask = true;
                        SPDLOG_INFO("ReDemake shadow mask (DX11): drawing {} lights (steps {}, bias {}, thickness {})",
                                    lightCount, lightCb[76], lightCb[77], lightCb[78]);
                    }
                    ID3D11ShaderResourceView* lDepthSrv[1] = { srcFb.depth_stencil_srv.Get() };
                    mContext->PSSetShaderResources(1, 1, lDepthSrv);
                    mContext->Draw(3, 0);
                    if (!useMask && lightCb[83] > 0.5f && lightCb[85] > 0.0f && sSunPs.Get() != nullptr &&
                        sSunBlend.Get() != nullptr) {
                        mContext->OMSetBlendState(sSunBlend.Get(), noBlendFactor, 0xFFFFFFFF);
                        mContext->PSSetShader(sSunPs.Get(), nullptr, 0);
                        mContext->Draw(3, 0);
                    }
                    ID3D11ShaderResourceView* lNoSrv[1] = { nullptr };
                    mContext->PSSetShaderResources(1, 1, lNoSrv);
                    ID3D11Buffer* lNoCb[1] = { nullptr };
                    mContext->PSSetConstantBuffers(6, 1, lNoCb);
                    mContext->OMSetBlendState(mPostBlend.Get(), noBlendFactor, 0xFFFFFFFF);
                    static bool sLoggedLights = false;
                    if (!sLoggedLights) {
                        sLoggedLights = true;
                        SPDLOG_INFO("ReDemake lights (DX11): drawing {} lights at the end of the frame (intensity {}, "
                                    "range {})",
                                    lightCount, lightIntensity, lightRange);
                    }
                }
            }
        }
    }
    gReDemakeLightsApplied = false;

    gReDemakeProjCount = 0;

    if (!depthDebug && !shadowMask && cvars->GetInteger("gEnhancements.RemakeBloom", 0) != 0) {
        const float bloomIntensity =
            PostClampInt(cvars->GetInteger("gEnhancements.RemakeBloomIntensity", 35), 0, 100) / 100.0f * 1.5f;
        const float bloomThreshold =
            PostClampInt(cvars->GetInteger("gEnhancements.RemakeBloomThreshold", 70), 30, 95) / 100.0f;
        DrawBloom(width, height, bloomThreshold, bloomIntensity);
    }

    // Put everything back the way DrawTriangles expects it.
    ID3D11ShaderResourceView* noSrv[1] = { nullptr };
    mContext->PSSetShaderResources(0, 1, noSrv);
    mContext->OMSetRenderTargets(1, prevRtv.GetAddressOf(), prevDsv.Get());
    mContext->RSSetViewports(1, &prevViewport);
    mContext->RSSetScissorRects(1, &prevScissor);
    mContext->RSSetState(prevRaster.Get());
    mContext->OMSetDepthStencilState(prevDepth.Get(), prevStencilRef);
    mContext->OMSetBlendState(prevBlend.Get(), prevBlendFactor, prevSampleMask);
    mContext->IASetInputLayout(prevLayout.Get());
    mContext->IASetPrimitiveTopology(prevTopology);
    mContext->IASetVertexBuffers(0, 1, prevVertexBuffer.GetAddressOf(), &prevStride, &prevOffset);
    mContext->VSSetShader(prevVs.Get(), nullptr, 0);
    mContext->PSSetShader(prevPs.Get(), nullptr, 0);
    mContext->PSSetShaderResources(0, 1, prevSrv0.GetAddressOf());
    // Forget the cached texture view so the next game draw binds its own again.
    mLastResourceViews[0].Reset();

    static bool sLoggedDraw = false;
    if (!sLoggedDraw) {
        sLoggedDraw = true;
        SPDLOG_INFO("ReDemake post-process (DX11): drawing effect on framebuffer {} ({}x{})", fb_id, width, height);
    }
    return (void*)mPostSrv.Get();
}
