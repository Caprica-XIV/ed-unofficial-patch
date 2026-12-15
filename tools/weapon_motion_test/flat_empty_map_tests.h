#pragma once

// Count the actual OM calls at the D3D boundary, forwarding to the real device.
// ID3D11DeviceContext's SDK slots 33 and 50 are verified by direct controls.
struct ForegroundOmSpy {
    using SetFn=void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*,UINT,ID3D11RenderTargetView*const*,ID3D11DepthStencilView*);
    using ClearFn=void (STDMETHODCALLTYPE*)(ID3D11DeviceContext*,ID3D11RenderTargetView*,const FLOAT*);
    inline static ForegroundOmSpy* active=nullptr;
    void** slots;void* originalSet;void* originalClear;
    unsigned sets=0,clears=0;
    static void STDMETHODCALLTYPE set(ID3D11DeviceContext* ctx,UINT n,ID3D11RenderTargetView*const* targets,ID3D11DepthStencilView* depth) {
        ++active->sets;reinterpret_cast<SetFn>(active->originalSet)(ctx,n,targets,depth);
    }
    static void STDMETHODCALLTYPE clear(ID3D11DeviceContext* ctx,ID3D11RenderTargetView* target,const FLOAT* color) {
        ++active->clears;reinterpret_cast<ClearFn>(active->originalClear)(ctx,target,color);
    }
    void patch(unsigned slot,void* value) {
        DWORD old=0,ignored=0;
        check(VirtualProtect(slots+slot,sizeof(void*),PAGE_READWRITE,&old)!=0,"foreground spy can set context slot");
        slots[slot]=value;
        check(VirtualProtect(slots+slot,sizeof(void*),old,&ignored)!=0,"foreground spy restores context protection");
    }
    explicit ForegroundOmSpy(ID3D11DeviceContext* ctx):slots(*reinterpret_cast<void***>(ctx)),originalSet(slots[33]),originalClear(slots[50]) {
        check(!active,"foreground spy is not nested");active=this;
        patch(33,reinterpret_cast<void*>(&set));patch(50,reinterpret_cast<void*>(&clear));
    }
    ~ForegroundOmSpy(){patch(33,originalSet);patch(50,originalClear);active=nullptr;}
    ForegroundOmSpy(const ForegroundOmSpy&)=delete;
    ForegroundOmSpy& operator=(const ForegroundOmSpy&)=delete;
};

// Clear-only frames use the same map contract as captured foreground draws.
// Exercise the production adapter on a real device, including its OM traffic.
inline void flatEmptyMapTests(ID3D11Device* dev,ID3D11DeviceContext* ctx) {
    using edvr::FlatForegroundMotion;
    constexpr unsigned width=16,height=8;
    D3D11_TEXTURE2D_DESC desc{};desc.Width=width;desc.Height=height;
    desc.MipLevels=desc.ArraySize=desc.SampleDesc.Count=1;
    desc.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
    desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> owners,depth;
    ComPtr<ID3D11ShaderResourceView> ownerView,depthView;
    ComPtr<ID3D11RenderTargetView> gameTarget;
    hr(dev->CreateTexture2D(&desc,nullptr,&owners));
    hr(dev->CreateShaderResourceView(owners.Get(),nullptr,&ownerView));
    hr(dev->CreateRenderTargetView(owners.Get(),nullptr,&gameTarget));
    desc.Format=DXGI_FORMAT_R32_FLOAT;desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    hr(dev->CreateTexture2D(&desc,nullptr,&depth));
    hr(dev->CreateShaderResourceView(depth.Get(),nullptr,&depthView));
    float camera[6][4]{};camera[3][2]=.0675f;
    FlatForegroundMotion motion;FlatForegroundMotion::Output output;
    ForegroundOmSpy calls(ctx);
    const float zero[4]{};ctx->ClearRenderTargetView(gameTarget.Get(),zero);
    ctx->OMSetRenderTargets(1,gameTarget.GetAddressOf(),nullptr);
    check(calls.sets==1 && calls.clears==1,"empty-map oracle counts the real D3D bind and clear slots");
    const auto prepare=[&](unsigned frame,bool reset,float emptyDepth) {
        auto prior=motion.mapView();
        if(prior) {
            ComPtr<ID3D11Resource> resource;prior->GetResource(&resource);
            ComPtr<ID3D11RenderTargetView> target;hr(dev->CreateRenderTargetView(resource.Get(),nullptr,&target));
            const float poison[4]={9,8,7,6};ctx->ClearRenderTargetView(target.Get(),poison);
        }
        ctx->VSSetShaderResources(13,1,prior.GetAddressOf());ctx->PSSetShaderResources(1,1,prior.GetAddressOf());
        calls.sets=calls.clears=0;
        check(motion.prepareH(ctx,ownerView.Get(),depthView.Get(),camera,frame,width,height,output) &&
              output.qualified && output.motion && output.frame==frame && output.depthNear==camera[3][2] &&
              output.resetRequired==reset,"empty map qualifies with the expected near and reset");
        std::printf("empty foreground OM calls: binds=%u clears=%u\n",calls.sets,calls.clears);
        check(calls.sets==0 && calls.clears==1,"empty foreground H clears once without rebinding render targets");
        ComPtr<ID3D11RenderTargetView> bound;ctx->OMGetRenderTargets(1,&bound,nullptr);
        check(bound==gameTarget,"empty map preserves the game's bound render target");
        ComPtr<ID3D11ShaderResourceView> vsView,psView;
        ctx->VSGetShaderResources(13,1,&vsView);ctx->PSGetShaderResources(1,1,&psView);
        check(vsView==prior && psView==prior,"empty map preserves its previous VS and PS read bindings");
        ComPtr<ID3D11Resource> resource;output.motion->GetResource(&resource);
        ComPtr<ID3D11Texture2D> texture;hr(resource.As(&texture));
        D3D11_TEXTURE2D_DESC stagingDesc{};texture->GetDesc(&stagingDesc);
        stagingDesc.Usage=D3D11_USAGE_STAGING;stagingDesc.BindFlags=0;stagingDesc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ComPtr<ID3D11Texture2D> staging;hr(dev->CreateTexture2D(&stagingDesc,nullptr,&staging));
        ctx->CopyResource(staging.Get(),texture.Get());D3D11_MAPPED_SUBRESOURCE mapped{};
        hr(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
        bool correct=true;
        for(unsigned y=0;y<height;++y) {
            const auto* row=reinterpret_cast<const float*>(static_cast<const unsigned char*>(mapped.pData)+y*mapped.RowPitch);
            for(unsigned x=0;x<width;++x)
                correct=correct && row[x*4]==0 && row[x*4+1]==0 && row[x*4+2]==emptyDepth && row[x*4+3]==0;
        }
        ctx->Unmap(staging.Get(),0);
        check(correct,"every empty-map pixel has the required CPU or GPU no-sample value");
    };
    motion.beginFrame(1);prepare(1,false,0);
    motion.beginFrame(2);prepare(2,false,0);
    camera[3][2]=.025f;motion.beginFrame(3);prepare(3,true,0);
    motion.beginFrame(4);prepare(4,false,0);
    // An all-refused GPU frame still requires the z=-1 sentinel.
    FlatForegroundMotion::Inputs inputs{};inputs.gpuIdentity=true;inputs.writerToken=1;
    check(!motion.capture(ctx,issue,0,1,0,0,0,5,inputs) && motion.drawRefusal() && !motion.refusal(),
          "empty-map GPU capture is refused locally at its primitive bound");
    motion.coverDraw(motion.drawRefusal());prepare(5,false,-1);
    check(output.coveredDraws==1,"empty GPU map retains its covered-draw receipt");
    motion.fail("unknown-writer");calls.sets=calls.clears=0;
    check(!motion.prepareH(ctx,ownerView.Get(),depthView.Get(),camera,5,width,height,output) &&
          !output.motion && !output.qualified && calls.sets==0 && calls.clears==0,
          "a failed empty frame does not publish or clear a qualified map");
    ID3D11ShaderResourceView* noView=nullptr;
    ctx->VSSetShaderResources(13,1,&noView);ctx->PSSetShaderResources(1,1,&noView);
    ctx->OMSetRenderTargets(0,nullptr,nullptr);
    ComPtr<ID3D11InfoQueue> queue;dev->QueryInterface(IID_PPV_ARGS(&queue));
    if(queue)for(UINT64 i=0;i<queue->GetNumStoredMessagesAllowedByRetrievalFilter();++i) {
        SIZE_T bytes=0;queue->GetMessage(i,nullptr,&bytes);std::vector<char> storage(bytes);
        auto* message=reinterpret_cast<D3D11_MESSAGE*>(storage.data());hr(queue->GetMessage(i,message,&bytes));
        if(message->Severity<=D3D11_MESSAGE_SEVERITY_WARNING){std::puts(message->pDescription);check(false,"empty map emits no D3D warnings/errors");}
    }
}
