// ImGui compiles its two shaders at run time with Windows' D3DCOMPILER_47.dll, and a DLL that needs that file doesn't load where it
// is missing or broken. ImGui is built with D3DCompile renamed to ClawzCompile (build.bat), which hands out the finished ones.
#define D3DCompile ClawzCompile
#include <d3dcompiler.h>
#include <atomic>
#include <cstring>
#include "imgui_vs.h"
#include "imgui_ps.h"

namespace
{
    class Blob final : public ID3DBlob
    {
    public:
        Blob(const BYTE* data, SIZE_T size) : m_data(data), m_size(size) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** out) override { *out = nullptr; return E_NOINTERFACE; }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
        ULONG STDMETHODCALLTYPE Release() override
        {
            const ULONG left = --m_refs;
            if (!left) delete this;
            return left;
        }
        void* STDMETHODCALLTYPE GetBufferPointer() override { return const_cast<BYTE*>(m_data); }
        SIZE_T STDMETHODCALLTYPE GetBufferSize() override { return m_size; }

    private:
        const BYTE* m_data;
        SIZE_T m_size;
        std::atomic<ULONG> m_refs{1};
    };
}

HRESULT WINAPI D3DCompile(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR target, UINT, UINT, ID3DBlob** code, ID3DBlob**)
{
    *code = !strcmp(target, "vs_4_0") ? new Blob(imgui_vs, sizeof(imgui_vs)) : new Blob(imgui_ps, sizeof(imgui_ps));
    return S_OK;
}
