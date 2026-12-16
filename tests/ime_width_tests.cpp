#include "ImeGuardWidthHint.h"
#include "ImeGuardClientProtocol.h"
#include "LocalIslandRoots.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"Failed: %d\n",__LINE__);std::exit(1);}}while(false)
static void TestXamlIdentity() {
    // 只验证映像选择，不调用内部入口，测试不依赖开发机的 Windows 版本。
    std::vector<unsigned char> image(0x111e000);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(image.data());
    dos->e_magic = IMAGE_DOS_SIGNATURE;
    dos->e_lfanew = 128;
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(image.data()+128);
    nt->Signature = IMAGE_NT_SIGNATURE;
    nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
    nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(image.size());
    nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG] = {512,sizeof(IMAGE_DEBUG_DIRECTORY)};
    auto debug = reinterpret_cast<IMAGE_DEBUG_DIRECTORY*>(image.data()+512);
    debug->Type = IMAGE_DEBUG_TYPE_CODEVIEW;
    debug->AddressOfRawData = 1024;
    debug->SizeOfData = 24;
    constexpr unsigned char id[]{0x52,0x53,0x44,0x53,0x13,0xb3,0x9b,0x69,0x0e,0x13,0xac,0xc7,
        0x1b,0x03,0x96,0x3a,0xf9,0xac,0xf5,0x61,1,0,0,0};
    constexpr unsigned char prefix[]{0x48,0x89,0x5c,0x24,0x08,0x55,0x56,0x57,0x41,0x56,0x41,0x57,
        0x48,0x8b,0xec,0x48,0x83,0xec,0x30,0x4c,0x8b,0xf1};
    constexpr size_t offset = 0x86b41c;
    memcpy(image.data()+1024,id,sizeof(id));
    memcpy(image.data()+offset,prefix,sizeof(prefix));
    auto module = reinterpret_cast<HMODULE>(image.data());
    const unsigned char* entry{};
    CHECK(SUCCEEDED(local_roots::Resolve(module,entry)) && entry==image.data()+offset);
    for (size_t i : {size_t{1028},size_t{1044},offset,offset+sizeof(prefix)-1}) {
        image[i]^=1;
        CHECK(FAILED(local_roots::Resolve(module,entry)) && !entry);
        image[i]^=1;
    }
    --nt->OptionalHeader.SizeOfImage;
    CHECK(FAILED(local_roots::Resolve(module,entry)) && !entry);
    CHECK(FAILED(local_roots::Resolve(nullptr,entry)) && !entry);
}
int main() {
    TestXamlIdentity();
    static_assert(offsetof(ime_guard::ClientBlock,widthHint)==72);
    ime_guard::WidthHint value;
    CHECK(!ime_guard::Valid(value));
    const auto window=CreateWindowExW(0,L"STATIC",L"",WS_POPUP,-32000,-32000,400,40,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    CHECK(window);value.milliDip=76000;value.dpi=GetDpiForWindow(window);CHECK(GetWindowRect(window,&value.taskbar));
    CHECK(ime_guard::Valid(value));CHECK(ime_guard::Matches(value,window));
    auto bad=value;bad.dpi++;CHECK(!ime_guard::Matches(bad,window));
    bad=value;bad.taskbar.left++;CHECK(!ime_guard::Matches(bad,window));
    bad=value;bad.milliDip=-1;CHECK(!ime_guard::Valid(bad));
    bad=value;bad.milliDip=513000;CHECK(!ime_guard::Valid(bad));
    bad=value;bad.taskbar.right=bad.taskbar.left;CHECK(!ime_guard::Valid(bad));
    DestroyWindow(window);CHECK(!ime_guard::Matches(value,window));
    std::puts("Width cache context checks passed");
}
