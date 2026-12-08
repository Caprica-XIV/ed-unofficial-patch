#include "black_hole.h"
#include <d3d11.h>
#include <windows.h>
#include <wrl/client.h>
#include <cstring>
#include <string>
#include "binding_shadow.h"
#include "shader_swap.h"
#include "../common/config.h"
#include "../common/log.h"
namespace edvr { namespace {
template<class T> using Ptr=Microsoft::WRL::ComPtr<T>;

// The test shader. Its input signature is the game's lens PS exactly
// (TEXCOORD0,2,3,4,5; no SV_Position), so it links to VS 4D516EF05C68FFA5.
// v0 = clip x, y and depth over w; v4 = sphere-local direction (the game
// normalises it and rotates it by cb2[5..7] to look the sky up).
// It keeps the game's cockpit occlusion (t0 depth test and discard) and its
// output scale (cb2[2].z gain x cb1[90].y exposure, alpha cb1[126].z), and paints the sphere
// magenta with a 15 degree latitude/longitude grid, so the footprint and the
// orientation are visible in each eye.
const char kTintHlsl[] = R"HLSL(
cbuffer CB1 : register(b1) { float4 cb1[211]; };
cbuffer CB2 : register(b2) { float4 cb2[8]; };
Texture2D<float4> depthTex : register(t0);
SamplerState pointClamp : register(s2);
struct In {
    float3 v0 : TEXCOORD0;
    float3 v1 : TEXCOORD2;
    float3 v2 : TEXCOORD3;
    float3 v3 : TEXCOORD4;
    float3 v4 : TEXCOORD5;
};
float4 main(In i) : SV_Target {
    float2 uv = i.v0.xy / i.v0.z * 0.5 + 0.5;
    uv.y = 1.0 - uv.y;
    float scene = depthTex.Sample(pointClamp, uv).x;
    if (scene - i.v0.z < 0.0) discard;
    float3 n = normalize(i.v4);
    float lat = degrees(asin(clamp(n.y, -1.0, 1.0)));
    float lon = degrees(atan2(n.z, n.x));
    float2 g = abs(frac(float2(lat, lon) / 15.0 + 0.5) - 0.5) * 15.0;
    float grid = 1.0 - smoothstep(0.4, 0.9, min(g.x, g.y));
    float3 c = lerp(float3(0.5, 0.0, 0.5), float3(4.0, 4.0, 4.0), grid);
    // The game scales its lens colour by cb2[2].z (12690 measured) before the
    // exposure cb1[90].y (1/256): without that gain the pattern is black.
    float gain = cb2[2].z * cb1[90].y;
#ifdef BH_SOLID
    return float4(c * gain, 1.0);
#else
    return float4(c * gain, cb1[126].z);
#endif
}
)HLSL";

enum Mode { kOff=0, kTint=1, kSolid=2 };
// Constant registers copied back about once a second while the lens is
// replaced, to see what the game feeds it (exposure, opacity, lens params).
constexpr UINT kCb1Regs=211, kCb2Regs=8;
struct State {
    Ptr<ID3D11PixelShader> shader, saved;
    ID3D11ClassInstance* classes[256]{};
    UINT count=0;
    bool engaged=false, failed=false, noted=false;
    unsigned declined=0;         // bits: reasons already logged
    std::string source;          // text the current shader was compiled from
    FILETIME stamp{};            // of the hot-reload file at that compile
    ULONGLONG lastCheck=0;
    int compiledMode=-1;         // mode the current shader was compiled for
    Ptr<ID3D11Buffer> probe1, probe2;   // staging copies of cb1 / cb2
    bool probePending=false, probeFailed=false;
    ULONGLONG lastProbe=0;
    float blendFactor[4]{};
} state;
Mode mode=kOff;
bool configured=false;
std::string hlslPath;

bool readFile(const std::string& path, std::string& out, FILETIME& stamp){
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if(!GetFileAttributesExA(path.c_str(),GetFileExInfoStandard,&fa))return false;
    stamp=fa.ftLastWriteTime;
    HANDLE h=CreateFileA(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
    if(h==INVALID_HANDLE_VALUE)return false;
    DWORD size=GetFileSize(h,nullptr),got=0;bool ok=size!=INVALID_FILE_SIZE && size<(1u<<20);
    if(ok){out.resize(size);ok=ReadFile(h,out.data(),size,&got,nullptr) && got==size;}
    CloseHandle(h);return ok;
}

// Pick the source (hot-reload file when set and readable, else the built-in
// text) and compile when it changed. The file is polled at most once a second.
void refreshShader(ID3D11DeviceContext* ctx){
    ULONGLONG now=GetTickCount64();
    const bool modeChanged=state.compiledMode!=static_cast<int>(mode);
    if(state.shader && !modeChanged && now-state.lastCheck<1000)return;
    state.lastCheck=now;
    std::string text;FILETIME stamp{};const char* origin="built-in";
    if(!hlslPath.empty()){
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if(state.shader && !modeChanged && GetFileAttributesExA(hlslPath.c_str(),GetFileExInfoStandard,&fa) &&
           CompareFileTime(&fa.ftLastWriteTime,&state.stamp)==0)return;
        if(readFile(hlslPath,text,stamp))origin="file";
    }
    if(text.empty())text.assign(kTintHlsl,sizeof(kTintHlsl)-1);
    if(state.shader && !modeChanged && text==state.source){state.stamp=stamp;return;}
    // BH_SOLID (mode solid) forces alpha 1; a hot-reload file may use it too.
    const SwapMacro solid[]={{"BH_SOLID","1"},{nullptr,nullptr}};
    Ptr<ID3D11PixelShader> made;
    made.Attach(shaderSwapCompilePs(ctx,text.data(),text.size(),"main","black_hole_lens",
        mode==kSolid?solid:nullptr,"black hole"));
    state.source=text;state.stamp=stamp;state.compiledMode=static_cast<int>(mode);
    if(made){
        state.shader=made;state.failed=false;
        Log::get().note("black hole: lens shader compiled from %s%s%s (%s).",origin,
            *origin=='f'?" ":"",*origin=='f'?hlslPath.c_str():"",mode==kSolid?"solid, alpha 1":"game's alpha");
    } else if(!state.shader){
        state.failed=true;   // nothing usable: the game keeps its own shader
        Log::get().note("black hole: lens shader compile failed (%s); the game's lens is drawn.",origin);
    } else {
        Log::get().note("black hole: recompile of %s failed; keeping the previous lens shader.",origin);
    }
}

// About once a second: copy cb1 and cb2 to staging, and on a later draw map
// them without waiting and log the registers the lens shader reads. Never
// stalls the render thread: a copy that is not ready yet is tried next draw.
void probeConstants(ID3D11DeviceContext* ctx, ID3D11Buffer* cb1, ID3D11Buffer* cb2){
    if(state.probeFailed)return;
    if(state.probePending){
        D3D11_MAPPED_SUBRESOURCE m1{},m2{};
        HRESULT h1=ctx->Map(state.probe1.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m1);
        if(h1==DXGI_ERROR_WAS_STILL_DRAWING)return;
        if(FAILED(h1)){state.probeFailed=true;return;}
        HRESULT h2=ctx->Map(state.probe2.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m2);
        if(h2==DXGI_ERROR_WAS_STILL_DRAWING){ctx->Unmap(state.probe1.Get(),0);return;}
        if(FAILED(h2)){ctx->Unmap(state.probe1.Get(),0);state.probeFailed=true;return;}
        const float* a=static_cast<const float*>(m1.pData);const float* b=static_cast<const float*>(m2.pData);
        auto r=[](const float* p,int i){return p+4*i;};
        const float *e=r(a,90),*o=r(a,126),*t=r(a,210);
        Log::get().note("black hole: probe cb1[90]=(%g %g %g %g) cb1[126]=(%g %g %g %g) cb1[210]=(%g %g %g %g) blend factor=(%g %g %g %g)",
            e[0],e[1],e[2],e[3],o[0],o[1],o[2],o[3],t[0],t[1],t[2],t[3],
            state.blendFactor[0],state.blendFactor[1],state.blendFactor[2],state.blendFactor[3]);
        Log::get().note("black hole: probe cb2[0..4]=(%g %g %g %g)(%g %g %g %g)(%g %g %g %g)(%g %g %g %g)(%g %g %g %g)",
            b[0],b[1],b[2],b[3],b[4],b[5],b[6],b[7],b[8],b[9],b[10],b[11],b[12],b[13],b[14],b[15],b[16],b[17],b[18],b[19]);
        ctx->Unmap(state.probe2.Get(),0);ctx->Unmap(state.probe1.Get(),0);
        state.probePending=false;
        return;
    }
    ULONGLONG now=GetTickCount64();
    if(now-state.lastProbe<1000 || !cb2)return;
    D3D11_BUFFER_DESC d2{};cb2->GetDesc(&d2);if(d2.ByteWidth<kCb2Regs*16)return;
    if(!state.probe1){
        Ptr<ID3D11Device> dev;ctx->GetDevice(&dev);
        D3D11_BUFFER_DESC sd{};sd.Usage=D3D11_USAGE_STAGING;sd.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        sd.ByteWidth=kCb1Regs*16;
        if(FAILED(dev->CreateBuffer(&sd,nullptr,&state.probe1))){state.probeFailed=true;return;}
        sd.ByteWidth=kCb2Regs*16;
        if(FAILED(dev->CreateBuffer(&sd,nullptr,&state.probe2))){state.probeFailed=true;return;}
    }
    D3D11_BOX b1{0,0,0,kCb1Regs*16,1,1},b2{0,0,0,kCb2Regs*16,1,1};
    ctx->CopySubresourceRegion(state.probe1.Get(),0,0,0,0,cb1,0,&b1);
    ctx->CopySubresourceRegion(state.probe2.Get(),0,0,0,0,cb2,0,&b2);
    Ptr<ID3D11BlendState> bs;UINT mask=0;ctx->OMGetBlendState(&bs,state.blendFactor,&mask);
    state.lastProbe=now;state.probePending=true;
}
}
namespace detail{bool g_blackHoleOn=false;}
void blackHoleConfigure(Config& cfg){
    std::string value=cfg.getString("experimental.black_hole_lens","off");
    Mode want=value=="tint"?kTint:value=="solid"?kSolid:kOff;
    std::string path=cfg.getString("experimental.black_hole_hlsl","");
    if(!configured || want!=mode || path!=hlslPath)
        Log::get().note("black hole: lens %s%s%s.",want==kTint?"test tint":want==kSolid?"test tint, opaque":"off (game's own)",
            path.empty()?"":", hot-reload file ",path.c_str());
    if(path!=hlslPath){state.lastCheck=0;state.stamp=FILETIME{};state.source.clear();state.failed=false;}
    configured=true;mode=want;hlslPath=path;
    detail::g_blackHoleOn=mode!=kOff;
}
bool blackHoleMatches(char kind,uint32_t count,uint32_t instances){
    return mode!=kOff && !state.failed && blackHoleShape(kind,count,instances) &&
        bindingShaderHash(BindSlot::Vs)==0x4D516EF05C68FFA5ull &&
        bindingShaderHash(BindSlot::Ps)==0x147E748F4CD3AE9Aull;
}
void blackHoleBegin(ID3D11DeviceContext* ctx){
    if(!ctx || mode==kOff || state.engaged || ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    // Eye targets only: the same VS also draws into a 256x256 offscreen
    // target, which this proof of concept leaves to the game.
    ID3D11RenderTargetView* targets[8]{};ctx->OMGetRenderTargets(8,targets,nullptr);
    UINT w=0,h=0;
    if(targets[0]){
        Ptr<ID3D11Resource> res;targets[0]->GetResource(&res);Ptr<ID3D11Texture2D> tex;
        if(SUCCEEDED(res.As(&tex))){D3D11_TEXTURE2D_DESC td{};tex->GetDesc(&td);w=td.Width;h=td.Height;}
    }
    for(auto* t:targets)if(t)t->Release();
    // Each reason a matched draw is left to the game is logged once, so a
    // flight where nothing changes says why.
    auto decline=[&](unsigned bit,const char* why){
        if(!(state.declined&bit)){state.declined|=bit;Log::get().note("black hole: matched lens draw left to the game (%ux%u): %s. Logged once.",w,h,why);}
    };
    if(w<512 || h<512){decline(1,"not an eye target");return;}
    Ptr<ID3D11ShaderResourceView> depth;ctx->PSGetShaderResources(0,1,&depth);if(!depth){decline(2,"no depth at t0");return;}
    Ptr<ID3D11Buffer> cb1;ctx->PSGetConstantBuffers(1,1,&cb1);if(!cb1){decline(4,"no cb1");return;}
    D3D11_BUFFER_DESC cd{};cb1->GetDesc(&cd);if(cd.ByteWidth<211*16){decline(8,"cb1 smaller than 211 registers");return;}
    refreshShader(ctx);
    if(!state.shader){decline(16,"no compiled shader");return;}
    {Ptr<ID3D11Buffer> cb2;ctx->PSGetConstantBuffers(2,1,&cb2);probeConstants(ctx,cb1.Get(),cb2.Get());}
    state.count=256;ctx->PSGetShader(&state.saved,state.classes,&state.count);
    ctx->PSSetShader(state.shader.Get(),nullptr,0);state.engaged=true;
    if(!state.noted){state.noted=true;Log::get().note("black hole: lens draw replaced at %ux%u (first time); original shader restored after each draw.",w,h);}
}
void blackHoleEnd(ID3D11DeviceContext* ctx){
    if(!state.engaged)return;
    ctx->PSSetShader(state.saved.Get(),state.classes,state.count);state.saved.Reset();
    for(UINT i=0;i<state.count;++i){state.classes[i]->Release();state.classes[i]=nullptr;}
    state.count=0;state.engaged=false;
}
void blackHoleShutdown(){state=State{};}
}
