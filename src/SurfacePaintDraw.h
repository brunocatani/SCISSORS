#pragma once
#include "SurfacePaint.h"
#include "SurfacePaintShaders.h"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <spdlog/spdlog.h>

// The half of surface paint that needs only D3D11: what a painted shape
// keeps (marks, holes, their cell grid), the pass's shaders, states and
// buffers, and the draws of one painted shape. It reads nothing from the
// engine: whoever draws hands each shape's streams over (ShapeStreams) and
// fills `pass` and `flesh`. SurfacePaint.cpp does that from the game; the
// offline lab from its own loaded meshes, so both draw with this code.
//
// It is a part of the one source file that includes it (everything is in
// that file's unnamed namespace): include it in exactly one translation
// unit of a program.
namespace scissors::surface_paint {
    namespace {
        // Vertex desc: nibble 0 stream size / 4, nibble 7 skin data offset / 4; flags from bit 44.
        constexpr std::uint64_t kSkinned=1ull<<50,kFullPrecision=1ull<<54,kHasPosition=1ull<<44,kHasUv=1ull<<45,kHasNormal=1ull<<47;
        // A vertex names its bones by byte, so a skin has at most 256. The
        // game's own bodies have under 60, but a body made for an extended
        // skeleton has more (BodyTalk's male body 73), and a shape refused
        // for its bone count takes no paint at all. The shaders' `bones[768]`
        // is three rows for each.
        constexpr std::uint32_t kMaxBones=256;
        // A shape keeps its last kMaxMarks marks; a new one past that replaces
        // the oldest. The caps are wide enough that a fight does not reach
        // them: the game's own decals are kept without limit (decals::keepAll). generation names each mark's write, so a run's handle to
        // a mark that was replaced (or a shape that was cleared) does nothing.
        constexpr std::size_t kMaxShapes=64,kMaxMarks=1024;
        // made: seconds on the paint clock when the blood was laid (or last fed).
        // kind (MarkKind, stored as a float as the shader reads it): 0 blood;
        // 1 a bruise (develops with age, never wet); 2 a speckle (blood in
        // fine droplets, thinning to none at its radius); 3 a burn (heat,
        // never blood: a flush, blisters and char, never wet); 4 a coat (blood
        // on a blade from its tip to a clean stop line, weapons only); 5 a
        // flush (the inflamed skin round an opening: red, never wet, never a
        // bruise's blue-purple).
        enum class MarkKind : std::uint32_t {Blood,Bruise,Speckle,Burn,Coat,Flush};
        struct Capsule {float ax,ay,az,radius;float bx,by,bz,strength;float made,kind;};
        // A trail mark a run is stretching (extend): its index and
        // generation and the end it was filed at in the cell grid. Every
        // frame of a live run moved one mark's end, and that alone rebuilt
        // the shape's whole grid and uploaded its marks, holes and grid again
        // on the render thread. The grid files an open mark kOpenSlack wider
        // round its filed end (as far as a run stretches one mark before it
        // starts the next, body_runs' kMarkLongest), so an end moving within
        // that of it stays in its cells and only the marks' rows change. More
        // candidates for a pixel to test, never fewer: the picture is the
        // same. A mark not stretched for kOpenLinger is filed tight again; a
        // shape with more than kOpenMarks open ones rebuilds as before.
        struct OpenMark {std::uint32_t index{},generation{};float bx{},by{},bz{};};
        constexpr std::size_t kOpenMarks=32;
        constexpr float kOpenSlack=3.0f,kOpenLinger=0.5f;
        // A hole in the shape's bind space: centre on the skin, unit axis into
        // the body, unit `across` perpendicular to it, the two radii and depth.
        // A long slash's groove takes up to 12 of them, beside the shots.
        constexpr std::size_t kMaxHoles=256;
        // The cell grid of a shape's paint (buildGrid): a body painted head to
        // toe gets cells of about 5 units, in 256 KB of lists.
        constexpr float kGridCellsPerAxis=24.0f,kGridCellMin=2.0f;
        constexpr std::size_t kGridEntries=65536;
        // ragged: how far the opening's edge wanders, in radii (torn exits
        // more); band: how far its surround reaches past the edge, game units
        // (bandOf); profile: what made it (surroundOf).
        struct Hole {float cx,cy,cz,rAcross;float ax,ay,az,depth;float mx,my,mz,rSide;float made,ragged,band;HoleProfile profile;};
        // The surround's band, in game units from the opening's edge (the lip
        // is a share of it, kLipShare). An entry's abrasion collar is one
        // radius wide, the look it always had; an exit's and a crater's torn
        // rim a third of the radius; a slit's and a split's follow the blade's
        // or the split's width (radiusSide), never its length, since their
        // edge is measured across them as past their ends (edgeGap). A
        // laser's char lip and seared band reach well past its narrow hole
        // (0.3 + 1.4 radii: 0.65 units round a 0.25 one); plasma's past its
        // wide one (0.35 + 0.9 radii: 1 unit round a 0.7 bolt hole, 2 round a
        // blast's 1.8). The burn mark laid round each reaches farther.
        float bandOf(HoleProfile profile,float rAcross,float rSide) {
            const float big=std::max(rAcross,rSide),narrow=std::min(rAcross,rSide);
            switch(profile) {
            case HoleProfile::BulletEntry:return big;
            case HoleProfile::BulletExit:return 0.3f*big+0.15f;
            case HoleProfile::Crater:return 0.3f*big;
            case HoleProfile::Slit:return 0.12f+0.6f*narrow;
            case HoleProfile::Split:return 0.3f+1.5f*narrow;
            case HoleProfile::LaserBurn:return 0.3f+1.4f*big;
            case HoleProfile::PlasmaBurn:return 0.35f+0.9f*big;
            }
            return big;
        }
        // A profile read from a save that names none of these (a corrupted
        // value) is a bullet's entry, as the shader draws it.
        constexpr std::uint32_t kLastProfile=static_cast<std::uint32_t>(HoleProfile::PlasmaBurn);
        constexpr float kBandReach=1.5f; // kPaintCommon's: nothing of a surround shows past this many bands
        // Hair is painted at its own draw, by its kind (decals::hairOverlay,
        // decals::hairStrands): an overlay into the G-buffer's albedo, strands into its albedo, gloss and specular.
        enum class HairKind : std::uint8_t {None,Overlay,Strands};
        struct DrawShape {
            RE::NiAVObject* shape{};void* indexHolder{};std::uint32_t indexCount{};bool cut{};
            std::uint32_t slot{},count{},holeCount{};std::uint64_t version{},grid{};
            // Hair: its kind, its material's texture offset and scale, and strands' alpha test threshold (of 255).
            HairKind hair{};float uv[4]{0.0f,0.0f,1.0f,1.0f};std::uint32_t threshold{};
            SurfaceClass surface{};    // the slot's, for the shader (count.z bits 2-3) and the grid's reach
            bool plating{};            // the slot's, for the shader (count.z bit 4)
            // rigid: an item's shape (the player's weapon, held or dropped),
            // painted right after the engine draws it (drawItem); held: the
            // held weapon's, for the report's pixel count.
            bool rigid{},held{};
        };
        // holes and open are copied when the grid version changed, marks when either did.
        // tints, blood: whether the marks hold any that tint (bruises, flushes,
        // burns) and any that cover (blood, speckles, coats), so a shape is
        // drawn only for what it has (drawShape); whoever fills marks sets
        // them (kindsOf), and left alone both draws are made.
        struct SlotData {std::uint64_t version{},grid{};std::vector<Capsule> marks;std::vector<Hole> holes;std::vector<OpenMark> open;bool tints{true},blood{true};};
        // Odd kinds tint, even kinds are blood, as kPaintCommon's marksAt takes them.
        void kindsOf(SlotData& data) {
            data.tints=data.blood=false;
            for(const auto& mark:data.marks)(static_cast<std::uint32_t>(mark.kind+0.5f)&1u?data.tints:data.blood)=true;
        }
        ID3DBlob* vertexCode{};ID3DBlob* itemCode{};ID3DBlob* pixelCode{};ID3DBlob* holeCode{};ID3DBlob* interiorCode{};ID3DBlob* hairCode{};ID3DBlob* strandCode{};
        struct Resources {
            bool tried{},ready{};
            ID3D11VertexShader* vs{};ID3D11VertexShader* itemVs{};ID3D11PixelShader* ps{};ID3D11PixelShader* holePs{};ID3D11BlendState* holeBlend{};
            ID3D11PixelShader* interiorPs{};ID3D11BlendState* interiorBlend{};ID3D11DepthStencilState* interiorDepth{};ID3D11RasterizerState* interiorRaster{};
            ID3D11PixelShader* hairPs{};ID3D11BlendState* hairBlend{};ID3D11PixelShader* strandPs{};ID3D11BlendState* strandBlend{};
            ID3D11Buffer* bones{};ID3D11Buffer* stains{};
            // grid: the cell grid of the slot's paint (kPaintCommon), its header for the constant buffer.
            struct SlotBuffers {
                ID3D11Buffer* marks{};ID3D11ShaderResourceView* markView{};ID3D11Buffer* holes{};ID3D11ShaderResourceView* holeView{};
                ID3D11Buffer* grid{};ID3D11ShaderResourceView* gridView{};float origin[4]{};std::uint32_t dims[4]{};
                std::uint64_t version{},gridVersion{};
            };
            std::array<SlotBuffers,kMaxShapes> slots{};
            ID3D11BlendState* blend{};ID3D11DepthStencilState* depth{};ID3D11RasterizerState* raster{};
            ID3D11SamplerState* fleshSampler{};
            struct Layout {std::uint64_t key{};ID3D11InputLayout* layout{};};
            std::array<Layout,24> layouts{};
        } gpu;
        // What the draws below count, for the owner's report: shapes drawn,
        // shapes passed over because they could not be drawn that frame, cut
        // insides drawn, uploads of a slot's mark rows and how many of those
        // also rebuilt its grid (OpenMark).
        std::uint64_t shapesDrawn{},shapesStale{},interiorsDrawn{},rowUploads{},gridBuilds{};
        // The pass's GPU time, world and bodies apart (timestamp queries read
        // back a few frames later without waiting; a slot still in flight is
        // skipped that frame).
        struct GpuTimer {ID3D11Query* disjoint{};ID3D11Query* at[3]{};bool issued{};};
        std::array<GpuTimer,4> timers{};std::size_t nextTimer{};
        struct PixelQuery {ID3D11Query* query{};bool issued{},held{};};
        std::array<PixelQuery,16> pixelQueries{};std::size_t nextPixelQuery{};
        // The emissive and motion vector targets (slots 4 and 5) as the engine bound them.
        // sceneDepth: the depth's shader view, read by the marks and holes
        // (kSceneDepthSlot) beside the read-only DSV, never beside the writable one.
        struct Pass {ID3D11RenderTargetView* targets[3]{};ID3D11RenderTargetView* normal{};ID3D11RenderTargetView* emissive{};ID3D11RenderTargetView* motion{};
            ID3D11DepthStencilView* depth{};ID3D11DepthStencilView* readOnly{};ID3D11ShaderResourceView* sceneDepth{};} pass;
        // t2: free in every paint shader (flesh t0/t1, hair diffuse t0, paint data t5-t7) and among the views SavedState puts back (t0-t7).
        constexpr UINT kSceneDepthSlot=2;
        // Render thread: the views last checked, and what the check found.
        struct FleshViews {ID3D11ShaderResourceView* meat{};ID3D11ShaderResourceView* collar{};bool checked{},usable{},linearise{};};
        FleshViews flesh{};
        template<class T> void release(T*& p){if(p){p->Release();p=nullptr;}}
        bool create(ID3D11Device* device) {
            gpu.tried=true;
            if(!vertexCode||!itemCode||!pixelCode||!holeCode||!interiorCode||!hairCode||!strandCode)return false;
            if(FAILED(device->CreateVertexShader(vertexCode->GetBufferPointer(),vertexCode->GetBufferSize(),nullptr,&gpu.vs))||
                FAILED(device->CreateVertexShader(itemCode->GetBufferPointer(),itemCode->GetBufferSize(),nullptr,&gpu.itemVs))||
                FAILED(device->CreatePixelShader(pixelCode->GetBufferPointer(),pixelCode->GetBufferSize(),nullptr,&gpu.ps))||
                FAILED(device->CreatePixelShader(holeCode->GetBufferPointer(),holeCode->GetBufferSize(),nullptr,&gpu.holePs))||
                FAILED(device->CreatePixelShader(interiorCode->GetBufferPointer(),interiorCode->GetBufferSize(),nullptr,&gpu.interiorPs))||
                FAILED(device->CreatePixelShader(hairCode->GetBufferPointer(),hairCode->GetBufferSize(),nullptr,&gpu.hairPs))||
                FAILED(device->CreatePixelShader(strandCode->GetBufferPointer(),strandCode->GetBufferSize(),nullptr,&gpu.strandPs)))return false;
            D3D11_BUFFER_DESC buffer{};buffer.Usage=D3D11_USAGE_DYNAMIC;buffer.BindFlags=D3D11_BIND_CONSTANT_BUFFER;buffer.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            buffer.ByteWidth=(2+kMaxBones*3)*16;
            if(FAILED(device->CreateBuffer(&buffer,nullptr,&gpu.bones)))return false;
            buffer.ByteWidth=4*16;
            if(FAILED(device->CreateBuffer(&buffer,nullptr,&gpu.stains)))return false;
            for(auto& slot:gpu.slots) {
                const auto rows=[&](UINT count,UINT stride,ID3D11Buffer*& out,ID3D11ShaderResourceView*& view)->bool {
                    D3D11_BUFFER_DESC b{};b.Usage=D3D11_USAGE_DYNAMIC;b.BindFlags=D3D11_BIND_SHADER_RESOURCE;b.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
                    b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;b.StructureByteStride=stride;b.ByteWidth=count*stride;
                    if(FAILED(device->CreateBuffer(&b,nullptr,&out)))return false;
                    D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=DXGI_FORMAT_UNKNOWN;v.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;v.Buffer.NumElements=count;
                    return SUCCEEDED(device->CreateShaderResourceView(out,&v,&view));
                };
                if(!rows(static_cast<UINT>(3*kMaxMarks),16,slot.marks,slot.markView)||!rows(static_cast<UINT>(4*kMaxHoles),16,slot.holes,slot.holeView)||
                    !rows(static_cast<UINT>(kGridEntries),4,slot.grid,slot.gridView))return false;
            }
            D3D11_BLEND_DESC blend{};auto& target=blend.RenderTarget[0];
            // Multiply: albedo * tint.
            target.BlendEnable=TRUE;target.SrcBlend=D3D11_BLEND_ZERO;target.DestBlend=D3D11_BLEND_SRC_COLOR;target.BlendOp=D3D11_BLEND_OP_ADD;
            target.SrcBlendAlpha=D3D11_BLEND_ZERO;target.DestBlendAlpha=D3D11_BLEND_ONE;target.BlendOpAlpha=D3D11_BLEND_OP_ADD;
            target.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN|D3D11_COLOR_WRITE_ENABLE_BLUE;
            // Material and specular: MAX, only the gloss and the specular strength. The wet
            // flag (.x) is left alone: setting it blew the blood out white under the sky.
            blend.IndependentBlendEnable=TRUE;
            for(int slot=1;slot<3;++slot) {
                auto& wetTarget=blend.RenderTarget[slot];
                wetTarget.BlendEnable=TRUE;wetTarget.SrcBlend=D3D11_BLEND_ONE;wetTarget.DestBlend=D3D11_BLEND_ONE;wetTarget.BlendOp=D3D11_BLEND_OP_MAX;
                wetTarget.SrcBlendAlpha=D3D11_BLEND_ONE;wetTarget.DestBlendAlpha=D3D11_BLEND_ONE;wetTarget.BlendOpAlpha=D3D11_BLEND_OP_MAX;
            }
            blend.RenderTarget[1].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_BLUE;
            blend.RenderTarget[2].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_GREEN;
            if(FAILED(device->CreateBlendState(&blend,&gpu.blend)))return false;
            // Blood and holes replace the skin's colour, gloss and specular (alpha blend).
            target.SrcBlend=D3D11_BLEND_SRC_ALPHA;target.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
            for(int slot=1;slot<3;++slot) {
                auto& holeTarget=blend.RenderTarget[slot];
                holeTarget.SrcBlend=D3D11_BLEND_SRC_ALPHA;holeTarget.DestBlend=D3D11_BLEND_INV_SRC_ALPHA;holeTarget.BlendOp=D3D11_BLEND_OP_ADD;
            }
            if(FAILED(device->CreateBlendState(&blend,&gpu.holeBlend)))return false;
            D3D11_DEPTH_STENCIL_DESC depth{};depth.DepthEnable=TRUE;depth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ZERO;depth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
            if(FAILED(device->CreateDepthStencilState(&depth,&gpu.depth)))return false;
            // Pulled a hair toward the camera, so the redrawn skin passes the depth it wrote.
            D3D11_RASTERIZER_DESC raster{};raster.FillMode=D3D11_FILL_SOLID;raster.CullMode=D3D11_CULL_NONE;raster.DepthClipEnable=TRUE;
            raster.DepthBias=-64;raster.SlopeScaledDepthBias=-1.0f;
            if(FAILED(device->CreateRasterizerState(&raster,&gpu.raster)))return false;
            D3D11_SAMPLER_DESC sampler{};sampler.Filter=D3D11_FILTER_MIN_MAG_MIP_LINEAR;
            sampler.AddressU=sampler.AddressV=sampler.AddressW=D3D11_TEXTURE_ADDRESS_WRAP;sampler.MaxLOD=D3D11_FLOAT32_MAX;
            if(FAILED(device->CreateSamplerState(&sampler,&gpu.fleshSampler)))return false;
            // The inside of a cut: every channel of the six targets written, not blended.
            D3D11_BLEND_DESC inside{};inside.IndependentBlendEnable=TRUE;
            for(auto& t:inside.RenderTarget)t.RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_ALL;
            if(FAILED(device->CreateBlendState(&inside,&gpu.interiorBlend)))return false;
            // Hair overlays: the wet red plus the lit colour times the tint
            // (dual source, so drawn with the lit target alone bound).
            D3D11_BLEND_DESC hair{};
            hair.RenderTarget[0].BlendEnable=TRUE;hair.RenderTarget[0].SrcBlend=D3D11_BLEND_ONE;hair.RenderTarget[0].DestBlend=D3D11_BLEND_SRC1_COLOR;
            hair.RenderTarget[0].BlendOp=D3D11_BLEND_OP_ADD;hair.RenderTarget[0].SrcBlendAlpha=D3D11_BLEND_ZERO;hair.RenderTarget[0].DestBlendAlpha=D3D11_BLEND_ONE;
            hair.RenderTarget[0].BlendOpAlpha=D3D11_BLEND_OP_ADD;
            hair.RenderTarget[0].RenderTargetWriteMask=D3D11_COLOR_WRITE_ENABLE_RED|D3D11_COLOR_WRITE_ENABLE_GREEN|D3D11_COLOR_WRITE_ENABLE_BLUE;
            if(FAILED(device->CreateBlendState(&hair,&gpu.hairBlend)))return false;
            // Hair strands: the albedo blends to the blood's (alpha), gloss and specular rise as the marks' do.
            blend.RenderTarget[0].SrcBlend=D3D11_BLEND_SRC_ALPHA;blend.RenderTarget[0].DestBlend=D3D11_BLEND_INV_SRC_ALPHA;
            for(int slot=1;slot<3;++slot) {
                auto& wetTarget=blend.RenderTarget[slot];
                wetTarget.SrcBlend=D3D11_BLEND_ONE;wetTarget.DestBlend=D3D11_BLEND_ONE;wetTarget.BlendOp=D3D11_BLEND_OP_MAX;
            }
            if(FAILED(device->CreateBlendState(&blend,&gpu.strandBlend)))return false;
            D3D11_DEPTH_STENCIL_DESC insideDepth{};insideDepth.DepthEnable=TRUE;insideDepth.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;insideDepth.DepthFunc=D3D11_COMPARISON_LESS_EQUAL;
            if(FAILED(device->CreateDepthStencilState(&insideDepth,&gpu.interiorDepth)))return false;
            // Pulled toward the camera as the marks are, so it wins over the inner face the engine drew there.
            D3D11_RASTERIZER_DESC insideRaster{};insideRaster.FillMode=D3D11_FILL_SOLID;insideRaster.CullMode=D3D11_CULL_NONE;insideRaster.DepthClipEnable=TRUE;
            insideRaster.DepthBias=-64;insideRaster.SlopeScaledDepthBias=-1.0f;
            if(FAILED(device->CreateRasterizerState(&insideRaster,&gpu.interiorRaster)))return false;
            D3D11_QUERY_DESC query{};
            for(auto& t:timers) {
                query.Query=D3D11_QUERY_TIMESTAMP_DISJOINT;
                if(FAILED(device->CreateQuery(&query,&t.disjoint)))return false;
                query.Query=D3D11_QUERY_TIMESTAMP;
                for(auto*& q:t.at)if(FAILED(device->CreateQuery(&query,&q)))return false;
            }
            query.Query=D3D11_QUERY_OCCLUSION;
            for(auto& q:pixelQueries)if(FAILED(device->CreateQuery(&query,&q.query)))return false;
            gpu.ready=true;
            return true;
        }
        // The input layout for a vertex desc: position, skin weights and indices.
        // A dynamic shape's position is slot 1's half4 (its desc reuses the
        // full precision bit for "position in the dynamic stream").
        // rigid: position and texture coordinates only, for kItemVertexShader.
        ID3D11InputLayout* layoutFor(ID3D11Device* device,std::uint64_t desc,bool dynamic,bool rigid) {
            // A shape without stored normals reads its first bytes as one; its lift is 0.
            const UINT normal=(desc&kHasNormal)?static_cast<UINT>((desc>>16)&0xF)*4:0u;
            // Texture coordinates (half2 at nibble 2 * 4); only the hair pass reads them.
            const UINT texcoord=(desc&kHasUv)?static_cast<UINT>((desc>>8)&0xF)*4:0u;
            const std::uint64_t key=(desc&0xF)|(((desc>>28)&0xF)<<4)|(dynamic?1ull<<8:(desc&kFullPrecision))|(rigid?1ull<<9:0ull)|(static_cast<std::uint64_t>(normal)<<12)|
                (static_cast<std::uint64_t>(texcoord)<<20);
            for(const auto& l:gpu.layouts)if(l.layout&&l.key==key)return l.layout;
            if(rigid) {
                const D3D11_INPUT_ELEMENT_DESC elements[2]{
                    {"POSITION",0,(desc&kFullPrecision)?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                    {"TEXCOORD",0,DXGI_FORMAT_R16G16_FLOAT,0,texcoord,D3D11_INPUT_PER_VERTEX_DATA,0}};
                for(auto& l:gpu.layouts)if(!l.layout) {
                    if(FAILED(device->CreateInputLayout(elements,2,itemCode->GetBufferPointer(),itemCode->GetBufferSize(),&l.layout)))return nullptr;
                    l.key=key;return l.layout;
                }
                return nullptr;
            }
            const UINT skin=static_cast<UINT>((desc>>28)&0xF)*4;
            const D3D11_INPUT_ELEMENT_DESC elements[5]{
                {"POSITION",0,!dynamic&&(desc&kFullPrecision)?DXGI_FORMAT_R32G32B32A32_FLOAT:DXGI_FORMAT_R16G16B16A16_FLOAT,dynamic?1u:0u,0,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"NORMAL",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,normal,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"BLENDWEIGHT",0,DXGI_FORMAT_R16G16B16A16_FLOAT,0,skin,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"BLENDINDICES",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,skin+8,D3D11_INPUT_PER_VERTEX_DATA,0},
                {"TEXCOORD",0,DXGI_FORMAT_R16G16_FLOAT,0,texcoord,D3D11_INPUT_PER_VERTEX_DATA,0}};
            for(auto& l:gpu.layouts)if(!l.layout) {
                if(FAILED(device->CreateInputLayout(elements,5,vertexCode->GetBufferPointer(),vertexCode->GetBufferSize(),&l.layout)))return nullptr;
                l.key=key;return l.layout;
            }
            return nullptr;
        }
        // kPaintCommon's blood reach by surface class: on cloth a mark grows to
        // kWickMax radii and its rim (both noises, kWeaveRim) carries it 1.5
        // of those; on a hard surface it splashes kHardShare of its radius,
        // no less than kHardSplash and no more than the radius, its calmer rim
        // (0.4 of the skin's) 1.12 of it.
        constexpr float kWickMax=1.8f,kClothRimReach=1.5f,kHardShare=0.35f,kHardSplash=0.6f,kHardRimReach=1.12f;
        float bloodReach(SurfaceClass surface,float radius) {
            switch(surface) {
            case SurfaceClass::Absorbent:return kClothRimReach*kWickMax*radius;
            case SurfaceClass::Hard:return kHardRimReach*std::min(radius,std::max(kHardSplash,radius*kHardShare));
            default:return 1.3f*radius;
            }
        }
        // The cell grid of a slot's paint (kPaintCommon), built when its paint
        // changes. A mark reaches 1.3 radii past its capsule (the blood's noisy
        // rim; on cloth and hard surfaces bloodReach), a bruise 1.15 (1.12), a
        // speckle its radius and a burn, which never wicks, 1.3 (its heat ends
        // where its radius plus half the rim noise, cloth's weave included,
        // does; a coat and a flush are filed with the same reach); a hole the
        // sphere round its centre holding the shader's depth test (largest
        // radius + 0.3) and its ragged opening and surround (largest radius *
        // (1 + ragged / 2) + band * kBandReach). Cells
        // start at kGridCellsPerAxis along the longest side, no smaller than
        // kGridCellMin, and grow until the lists fit kGridEntries.
        struct PaintBox {float lo[3]{},hi[3]{};};
        struct GridScratch {std::vector<PaintBox> boxes;std::vector<std::uint32_t> list;} gridScratch;
        void buildGrid(const SlotData& paint,SurfaceClass surface,Resources::SlotBuffers& slot) {
            auto& boxes=gridScratch.boxes;auto& list=gridScratch.list;
            boxes.clear();list.clear();
            for(const auto& k:paint.marks) {
                const float r=k.kind>2.5f?1.3f*k.radius:k.kind>1.5f?k.radius:k.kind>0.5f?1.15f*k.radius:bloodReach(surface,k.radius);
                boxes.push_back({{std::min(k.ax,k.bx)-r,std::min(k.ay,k.by)-r,std::min(k.az,k.bz)-r},{std::max(k.ax,k.bx)+r,std::max(k.ay,k.by)+r,std::max(k.az,k.bz)+r}});
            }
            // An open trail's box holds every end within kOpenSlack of the end it is filed at.
            for(const auto& o:paint.open) {
                if(o.index>=paint.marks.size())continue;
                const auto& k=paint.marks[o.index];auto& box=boxes[o.index];
                const float r=k.kind>2.5f?1.3f*k.radius:k.kind>1.5f?k.radius:k.kind>0.5f?1.15f*k.radius:bloodReach(surface,k.radius);
                const float end[3]{o.bx,o.by,o.bz};
                for(int a=0;a<3;++a){box.lo[a]=std::min(box.lo[a],end[a]-kOpenSlack-r);box.hi[a]=std::max(box.hi[a],end[a]+kOpenSlack+r);}
            }
            for(const auto& h:paint.holes) {
                const float big=std::max(h.rAcross,h.rSide),deep=big+0.3f,wide=big*(1.0f+0.5f*std::fabs(h.ragged))+h.band*kBandReach;
                const float r=std::sqrt(deep*deep+wide*wide)+0.1f;
                boxes.push_back({{h.cx-r,h.cy-r,h.cz-r},{h.cx+r,h.cy+r,h.cz+r}});
            }
            std::fill(std::begin(slot.dims),std::end(slot.dims),0u);
            if(boxes.empty()){list.assign(4,0u);return;}
            float lo[3]{boxes[0].lo[0],boxes[0].lo[1],boxes[0].lo[2]},hi[3]{boxes[0].hi[0],boxes[0].hi[1],boxes[0].hi[2]};
            for(const auto& b:boxes)for(int a=0;a<3;++a){lo[a]=std::min(lo[a],b.lo[a]);hi[a]=std::max(hi[a],b.hi[a]);}
            const float longest=std::max({hi[0]-lo[0],hi[1]-lo[1],hi[2]-lo[2]});
            float size=std::max(kGridCellMin,longest/kGridCellsPerAxis);
            std::uint32_t dims[3]{};std::size_t cells{};
            const auto span=[&](const PaintBox& b,int a,std::uint32_t& first,std::uint32_t& last) {
                const auto index=[&](float v){return static_cast<std::uint32_t>(std::clamp(std::floor((v-lo[a])/size),0.0f,static_cast<float>(dims[a]-1)));};
                first=index(b.lo[a]);last=index(b.hi[a]);
            };
            const auto covered=[&](const PaintBox& b)->std::size_t {
                std::uint32_t f[3],l[3];for(int a=0;a<3;++a)span(b,a,f[a],l[a]);
                return static_cast<std::size_t>(l[0]-f[0]+1)*(l[1]-f[1]+1)*(l[2]-f[2]+1);
            };
            for(;;size*=1.5f) {
                for(int a=0;a<3;++a)dims[a]=static_cast<std::uint32_t>(std::floor((hi[a]-lo[a])/size))+1u;
                cells=static_cast<std::size_t>(dims[0])*dims[1]*dims[2];
                std::size_t entries=4*cells;
                for(const auto& b:boxes)entries+=covered(b);
                if(entries<=kGridEntries||cells==1)break;
            }
            // Ranges first (marks, then holes), each cell's list in ascending index order.
            list.assign(4*cells,0u);
            const std::size_t marks=paint.marks.size();
            const auto each=[&](std::size_t item,auto&& visit) {
                std::uint32_t f[3],l[3];for(int a=0;a<3;++a)span(boxes[item],a,f[a],l[a]);
                for(auto z=f[2];z<=l[2];++z)for(auto y=f[1];y<=l[1];++y)for(auto x=f[0];x<=l[0];++x)
                    visit((static_cast<std::size_t>(z)*dims[1]+y)*dims[0]+x);
            };
            for(std::size_t i=0;i<boxes.size();++i)each(i,[&](std::size_t cell){++list[2*((i<marks?0:cells)+cell)+1];});
            std::uint32_t offset=static_cast<std::uint32_t>(4*cells);
            for(std::size_t r=0;r<2*cells;++r){list[2*r]=offset;offset+=list[2*r+1];list[2*r+1]=0;}
            list.resize(offset);
            for(std::size_t i=0;i<boxes.size();++i) {
                const auto index=static_cast<std::uint32_t>(i<marks?i:i-marks);
                each(i,[&](std::size_t cell){auto* range=&list[2*((i<marks?0:cells)+cell)];list[range[0]+range[1]++]=index;});
            }
            slot.origin[0]=lo[0];slot.origin[1]=lo[1];slot.origin[2]=lo[2];slot.origin[3]=size;
            slot.dims[0]=dims[0];slot.dims[1]=dims[1];slot.dims[2]=dims[2];slot.dims[3]=static_cast<std::uint32_t>(cells);
        }
        template<class T> bool upload(ID3D11DeviceContext* c,ID3D11Buffer* buffer,const T* data,std::size_t bytes) {
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if(FAILED(c->Map(buffer,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
            std::memcpy(mapped.pData,data,bytes);c->Unmap(buffer,0);return true;
        }
        // The Bones buffer as the shaders declare it: the redraw's lift
        // (shape.x), the material's texture transform (uv), then three rows a
        // bone. Only `bytes`, the part this shape's bones fill, is uploaded;
        // no vertex names a row past it, and the rest is left unset.
        struct BoneRows {
            static constexpr std::size_t kBones=8;
            std::array<float,(2+kMaxBones*3)*4> values;
            std::size_t bytes{};
            float& lift() {return values[0];}
        };
        // What a painted shape draws from this frame, read by whoever owns the
        // shape (the plugin from the engine's geometry, the lab from its own):
        // its vertex records with their descriptor and byte offset; a dynamic
        // shape's positions, a second stream; the index list it draws (a
        // dismembered shape's leaves the hidden parts out, so no mark is drawn
        // where a severed limb was) with its byte offset; its bone palette,
        // three rows a bone as the skinning shader reads them (none for a
        // rigid shape); and how far a face's redraw stands off its skin.
        struct ShapeStreams {
            std::uint64_t desc{};
            ID3D11Buffer* vertices{};UINT offset{};
            ID3D11Buffer* positions{};UINT positionStride{},positionOffset{};
            ID3D11Buffer* indices{};UINT indexOffset{};
            const void* palette{};std::uint32_t bones{};
            bool dynamic{};
            float lift{};
        };
        // Binds one painted shape for its draws: its palette, marks, holes and
        // grid, stains and vertex streams. False when it cannot be drawn this
        // frame. depth: the viewport's depth range the scene depth was written
        // with (sceneBehind undoes it), low and 1 / span.
        struct DepthRange {float low{0.0f},scale{1.0f};};
        bool bindShape(ID3D11DeviceContext* c,ID3D11Device* device,const DrawShape& d,const ShapeStreams& s,const std::array<SlotData,kMaxShapes>& slotData,float now,BoneRows& rows,
            DepthRange depth={}) {
            const auto desc=s.desc;const bool dynamic=s.dynamic;
            std::uint32_t bones=s.bones;
            auto* vb=s.vertices;auto* ib=s.indices;
            auto* layout=layoutFor(device,desc,dynamic,d.rigid);
            if(!vb||!ib||!d.indexCount||!layout){++shapesStale;return false;}
            float* boneRows=rows.values.data()+BoneRows::kBones;
            if(d.rigid) {
                // Its world rows are the engine's own, left bound by its draw (kItemVertexShader).
                std::fill_n(boneRows,12,0.0f);
                bones=1;
            }else std::memcpy(boneRows,s.palette,static_cast<std::size_t>(bones)*48);
            rows.bytes=(BoneRows::kBones+static_cast<std::size_t>(bones)*12)*sizeof(float);
            rows.values[1]=rows.values[2]=rows.values[3]=0.0f;
            rows.lift()=s.lift;
            std::memcpy(&rows.values[4],d.uv,sizeof(d.uv));
            if(!upload(c,gpu.bones,rows.values.data(),rows.bytes))return false;
            // The slot's marks and holes, uploaded when they changed.
            auto& slotGpu=gpu.slots[d.slot];
            if(slotGpu.version!=d.version) {
                const auto& paint=slotData[d.slot];
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if(FAILED(c->Map(slotGpu.marks,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
                auto* m=static_cast<float*>(mapped.pData);
                for(const auto& k:paint.marks) {
                    const float row[12]{k.ax,k.ay,k.az,k.radius,k.bx,k.by,k.bz,k.strength,k.made,k.kind,0.0f,0.0f};
                    std::memcpy(m,row,sizeof(row));m+=12;
                }
                c->Unmap(slotGpu.marks,0);
                // Holes and the grid only when what the grid is filed from changed (OpenMark).
                if(slotGpu.gridVersion!=d.grid) {
                    if(FAILED(c->Map(slotGpu.holes,0,D3D11_MAP_WRITE_DISCARD,0,&mapped)))return false;
                    auto* h=static_cast<float*>(mapped.pData);
                    for(const auto& k:paint.holes) {
                        const float row[16]{k.cx,k.cy,k.cz,k.rAcross,k.ax,k.ay,k.az,k.depth,k.mx,k.my,k.mz,k.rSide,k.made,k.ragged,k.band,static_cast<float>(k.profile)};
                        std::memcpy(h,row,sizeof(row));h+=16;
                    }
                    c->Unmap(slotGpu.holes,0);
                    buildGrid(paint,d.surface,slotGpu);
                    if(!upload(c,slotGpu.grid,gridScratch.list.data(),gridScratch.list.size()*sizeof(std::uint32_t)))return false;
                    slotGpu.gridVersion=d.grid;++gridBuilds;
                }
                slotGpu.version=d.version;++rowUploads;
            }
            struct {std::uint32_t count[4];float clock[4];float grid[4];std::uint32_t cells[4];} cb{};
            cb.count[0]=d.count;cb.count[1]=d.holeCount;cb.count[3]=d.threshold;
            cb.count[2]=(flesh.usable?1u:0u)|(flesh.usable&&flesh.linearise?2u:0u)|(static_cast<std::uint32_t>(d.surface)<<2)|(d.plating?16u:0u);
            cb.clock[0]=now;cb.clock[1]=depth.low;cb.clock[2]=depth.scale;
            std::memcpy(cb.grid,slotGpu.origin,sizeof(cb.grid));std::memcpy(cb.cells,slotGpu.dims,sizeof(cb.cells));
            if(!upload(c,gpu.stains,&cb,sizeof(cb)))return false;
            ID3D11ShaderResourceView* paintViews[3]{slotGpu.markView,slotGpu.holeView,slotGpu.gridView};
            c->PSSetShaderResources(5,3,paintViews);
            const UINT stride=static_cast<UINT>(desc&0xF)*4;
            c->IASetInputLayout(layout);
            ID3D11Buffer* streams[2]{vb,s.positions};const UINT strides[2]{stride,s.positionStride},offsets[2]{s.offset,s.positionOffset};
            c->IASetVertexBuffers(0,dynamic?2u:1u,streams,strides,offsets);
            c->IASetIndexBuffer(ib,DXGI_FORMAT_R16_UINT,s.indexOffset);
            return true;
        }
        // One painted shape in the G-buffer pass: a cut's inside, then marks, then holes.
        bool drawShape(ID3D11DeviceContext* c,ID3D11Device* device,const DrawShape& d,const ShapeStreams& s,const std::array<SlotData,kMaxShapes>& slotData,UINT instances,float now,
            DepthRange depth={}) {
            BoneRows rows;
            if(!bindShape(c,device,d,s,slotData,now,rows,depth))return false;
            // A cut shape's inside first, unlifted: it writes
            // depth, and a lift toward the camera would carry its skin
            // past the scene depth.
            if(d.cut&&pass.normal&&pass.emissive&&pass.motion&&pass.depth) {
                const float lift=rows.lift();
                rows.lift()=0.0f;
                if(upload(c,gpu.bones,rows.values.data(),rows.bytes)) {
                    // It writes the depth the marks read: their view leaves first and comes back after.
                    ID3D11ShaderResourceView* noDepth[1]{};
                    c->PSSetShaderResources(kSceneDepthSlot,1,noDepth);
                    ID3D11RenderTargetView* six[6]{pass.targets[0],pass.normal,pass.targets[1],pass.targets[2],pass.emissive,pass.motion};
                    c->OMSetRenderTargets(6,six,pass.depth);
                    c->OMSetBlendState(gpu.interiorBlend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.interiorDepth,0);c->RSSetState(gpu.interiorRaster);
                    ID3D11ShaderResourceView* meat[1]{flesh.usable?flesh.meat:nullptr};
                    c->PSSetShaderResources(0,1,meat);c->PSSetSamplers(0,1,&gpu.fleshSampler);
                    c->PSSetShader(gpu.interiorPs,nullptr,0);
                    c->DrawIndexedInstanced(d.indexCount,instances,0,0,0);
                    ++interiorsDrawn;
                    c->OMSetRenderTargets(3,pass.targets,pass.readOnly);
                    c->PSSetShaderResources(kSceneDepthSlot,1,&pass.sceneDepth);
                    c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.depth,0);c->RSSetState(gpu.raster);
                    c->PSSetShader(gpu.ps,nullptr,0);
                }
                rows.lift()=lift;
                if(!upload(c,gpu.bones,rows.values.data(),rows.bytes))return false;
            }
            // Bruises, flushes and burns tint the skin first; then blood covers
            // it and the openings are cut through, in one draw (kHoleShader).
            const auto& kinds=slotData[d.slot];
            if(d.count&&kinds.tints)c->DrawIndexedInstanced(d.indexCount,instances,0,0,0);
            if(d.holeCount||(d.count&&kinds.blood)) {
                ID3D11ShaderResourceView* views[2]{flesh.usable?flesh.meat:nullptr,flesh.usable?flesh.collar:nullptr};
                c->PSSetShaderResources(0,2,views);c->PSSetSamplers(0,1,&gpu.fleshSampler);
                c->PSSetShader(gpu.holePs,nullptr,0);c->OMSetBlendState(gpu.holeBlend,nullptr,0xFFFFFFFF);
                c->DrawIndexedInstanced(d.indexCount,instances,0,0,0);
                c->PSSetShader(gpu.ps,nullptr,0);c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);
            }
            ++shapesDrawn;
            return true;
        }
        bool compile(const char* source,std::size_t length,const char* name,const char* target,ID3DBlob*& code) {
            ID3DBlob* errors{};
            // Pixel shaders share blood's ageing (kBloodAgeing), the paint
            // constant buffer and helpers (kPaintCommon) and the openings'
            // surround (kPaintSurround); what a shader does not call compiles out.
            std::string text=target[0]=='p'?std::string(kBloodAgeing)+kPaintCommon+kPaintSurround:std::string();
            text.append(source,length);
            const HRESULT result=D3DCompile(text.data(),text.size(),name,nullptr,nullptr,"main",target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
            if(FAILED(result)) {
                spdlog::error("Surface paint: {} did not compile: {}",name,errors?static_cast<const char*>(errors->GetBufferPointer()):"no message");
                release(errors);return false;
            }
            release(errors);return true;
        }
        // Every paint shader, compiled into the blobs create() and layoutFor()
        // read. False, logged, when one does not compile.
        bool compileShaders() {
            return compile(kVertexShader,sizeof(kVertexShader)-1,"SCISSORS paint VS","vs_5_0",vertexCode)&&
                compile(kItemVertexShader,sizeof(kItemVertexShader)-1,"SCISSORS item paint VS","vs_5_0",itemCode)&&
                compile(kPixelShader,sizeof(kPixelShader)-1,"SCISSORS paint PS","ps_5_0",pixelCode)&&
                compile(kHoleShader,sizeof(kHoleShader)-1,"SCISSORS hole PS","ps_5_0",holeCode)&&
                compile(kInteriorShader,sizeof(kInteriorShader)-1,"SCISSORS interior PS","ps_5_0",interiorCode)&&
                compile(kHairShader,sizeof(kHairShader)-1,"SCISSORS hair PS","ps_5_0",hairCode)&&
                compile(kStrandShader,sizeof(kStrandShader)-1,"SCISSORS strand PS","ps_5_0",strandCode);
        }
        // What the bodies' marks and holes draw with, bound once before the
        // shapes (drawShape): the G-buffer's albedo, material and specular
        // targets with the scene's read-only depth, the marks' blend, depth and
        // raster states, the skinned vertex shader and the marks' pixel shader,
        // the bone and paint constant buffers, and the scene depth's view
        // (pass.sceneDepth) the marks and holes read. The camera and stereo
        // buffers (b12, b8) are the owner's.
        void bindBodies(ID3D11DeviceContext* c,ID3D11RenderTargetView* const* targets,ID3D11DepthStencilView* readOnlyDepth) {
            c->OMSetRenderTargets(3,targets,readOnlyDepth);
            c->OMSetBlendState(gpu.blend,nullptr,0xFFFFFFFF);c->OMSetDepthStencilState(gpu.depth,0);c->RSSetState(gpu.raster);
            c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            c->VSSetShader(gpu.vs,nullptr,0);c->PSSetShader(gpu.ps,nullptr,0);
            c->GSSetShader(nullptr,nullptr,0);c->HSSetShader(nullptr,nullptr,0);c->DSSetShader(nullptr,nullptr,0);
            ID3D11Buffer* ours[2]{gpu.bones,gpu.stains};
            c->VSSetConstantBuffers(10,2,ours);c->PSSetConstantBuffers(11,1,&gpu.stains);
            c->PSSetShaderResources(kSceneDepthSlot,1,&pass.sceneDepth);
        }
    }
}
