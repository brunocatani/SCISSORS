#include "SurfacePaint.h"
#include "HookSites.h"
#include <REL/Relocation.h>
#include <Windows.h>
#include <d3d11.h>
#include <array>
#include <atomic>
#include <cstring>
#include <spdlog/spdlog.h>

namespace scissors::surface_paint {
    namespace {
        // FO4VR 1.2.72 (RVAs). The G-buffer end job: its lambda's _Func_impl
        // vtable 30B7D78, whose _Do_call slot (+0x10) holds the thunk 2867C50
        // (add rcx,8; jmp 2845030); queued once per world frame by the LEA at 2844F1A.
        constexpr std::uintptr_t kGBufferEndSlot=0x30B7D88,kGBufferEndCall=0x2867C50,kGBufferEndQueue=0x2844F1A;
        constexpr std::array<std::uint8_t,7> kQueueBytes{0x48,0x8D,0x05,0x57,0x2E,0x87,0x00};
        constexpr std::array<std::uint8_t,9> kThunkBytes{0x48,0x83,0xC1,0x08,0xE9,0xD7,0xD3,0xFD,0xFF};
        // The context the submission thread draws with ([6235AB0], written by
        // 1D993D0 at 1D993F6) and the Renderer whose colour targets hold the
        // G-buffer views (LEA at 1DBAA8B; RTV at +0xA78 + physical * 0x30).
        constexpr std::uintptr_t kContext=0x6235AB0,kContextWrite=0x1D993F6;
        constexpr std::uintptr_t kRenderer=0x6239340,kRendererLea=0x1DBAA8B;
        constexpr std::uintptr_t kColourRtv=0xA78,kColourStride=0x30;
        constexpr std::uint32_t kColourTargets=145;
        // The RenderTargetManager's logical-to-physical colour map (read at 1DB9E14).
        constexpr std::uintptr_t kTargetManager=0x38AC010,kColourMap=0x13BC,kColourMapRead=0x1DB9E14;
        constexpr std::array<std::uint8_t,8> kColourMapBytes{0x44,0x8B,0x8C,0x81,0xBC,0x13,0x00,0x00};
        // The stereo selector the G-buffer bind uses (True Scopes may replace it: call it).
        constexpr std::uintptr_t kSelector=0x1D947D0;
        constexpr std::array<std::uint8_t,5> kSelectorBytes{0x0F,0xB6,0x41,0x04,0xC3};
        constexpr std::uint32_t kAlbedoStereo=0x63,kAlbedoMono=0x1C;

        using DoCall=void(*)(void*);
        using Selector=std::uint8_t(*)(void*);
        DoCall gbufferEnd{};
        Selector selector{};
        std::uintptr_t base{};

        // Hook-path counters, read by the hook's own rate-limited report.
        std::uint64_t calls{},albedoBound{},otherBound{},unresolved{},faults{};
        std::uint64_t lastReport{};

        std::uintptr_t rel32(std::uintptr_t site,std::size_t operand,std::size_t length) {
            std::int32_t value{};std::memcpy(&value,reinterpret_cast<const void*>(site+operand),4);
            return site+length+value;
        }
        bool bytesAt(std::uintptr_t rva,const std::uint8_t* bytes,std::size_t count) {
            return std::memcmp(reinterpret_cast<const void*>(base+rva),bytes,count)==0;
        }

        // The albedo target's RTV this frame: the one the G-buffer bound in slot 0.
        ID3D11RenderTargetView* albedoView() {
            const bool stereo=selector(reinterpret_cast<void*>(base+kRenderer))!=0;
            const std::uint32_t logical=stereo?kAlbedoStereo:kAlbedoMono;
            const auto physical=*reinterpret_cast<const std::uint32_t*>(base+kTargetManager+kColourMap+logical*4);
            if(physical>=kColourTargets)return nullptr;
            return *reinterpret_cast<ID3D11RenderTargetView* const*>(base+kRenderer+kColourRtv+physical*kColourStride);
        }

        // Step one of the pass: proves the hook runs where the G-buffer is
        // still bound (slot 0 is the albedo view) on the submission thread.
        void paint() {
            ++calls;
            auto* context=*reinterpret_cast<ID3D11DeviceContext* const*>(base+kContext);
            auto* albedo=context?albedoView():nullptr;
            if(!albedo){++unresolved;return;}
            ID3D11RenderTargetView* bound[1]{};
            context->OMGetRenderTargets(1,bound,nullptr);
            if(bound[0]==albedo)++albedoBound;else ++otherBound;
            if(bound[0])bound[0]->Release();
        }
        void report() {
            const auto now=GetTickCount64();
            if(now-lastReport<5000)return;
            lastReport=now;
            spdlog::info("SURFACE_PAINT G-buffer end: calls={} albedoBound={} otherBound={} unresolved={} faults={} thread={}",
                calls,albedoBound,otherBound,unresolved,faults,GetCurrentThreadId());
            calls=albedoBound=otherBound=unresolved=0;
        }
        bool guardedPaint() {
            __try {paint();return true;}
            __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
        }
        void gbufferEndHook(void* job) {
            gbufferEnd(job);
            if(!guardedPaint())++faults;
            report();
        }
    }

    bool install() noexcept {
        try {
            base=REL::Module::get().base();
            const auto callee=hook_sites::slotCallee(base+kGBufferEndSlot,base+kGBufferEndCall,"Surface paint");
            const bool valid=callee&&bytesAt(kGBufferEndQueue,kQueueBytes.data(),kQueueBytes.size())&&
                rel32(base+kGBufferEndQueue,3,7)==base+kGBufferEndSlot-0x10&&
                bytesAt(kGBufferEndCall,kThunkBytes.data(),kThunkBytes.size())&&
                // MOV [rip+disp],RAX to the context global.
                bytesAt(kContextWrite,std::array<std::uint8_t,3>{0x48,0x89,0x05}.data(),3)&&rel32(base+kContextWrite,3,7)==base+kContext&&
                // LEA RAX,[rip+disp] to the Renderer.
                bytesAt(kRendererLea,std::array<std::uint8_t,3>{0x48,0x8D,0x05}.data(),3)&&rel32(base+kRendererLea,3,7)==base+kRenderer&&
                bytesAt(kColourMapRead,kColourMapBytes.data(),kColourMapBytes.size())&&
                hook_sites::callable(base+kSelector,kSelectorBytes);
            if(!valid){spdlog::error("Surface paint binary preflight failed; surface paint is off");return false;}
            gbufferEnd=reinterpret_cast<DoCall>(callee);
            selector=reinterpret_cast<Selector>(base+kSelector);
            const auto hook=reinterpret_cast<std::uintptr_t>(&gbufferEndHook);
            REL::safe_write(base+kGBufferEndSlot,&hook,sizeof(hook));
            spdlog::info("Surface paint: G-buffer end hook installed");
            return true;
        }catch(...){spdlog::error("Surface paint preflight failed; surface paint is off");return false;}
    }
}
