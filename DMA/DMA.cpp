#include "DMA.h"
#include <sstream>
#include <fstream>
#include <filesystem>
#include <memory>
#include <thread>
#include <chrono>

namespace km
{
    // ---- VFS callback for CR3 fix dtb.txt size ------------------------------

    static uint64_t s_dtb_file_size = 0x80000;

    static VOID VfsAddFileCb(HANDLE h, LPCSTR uszName, ULONG64 cb, PVOID pExInfo)
    {
        if (strcmp(uszName, "dtb.txt") == 0)
            s_dtb_file_size = cb;
    }

    // ---- internal: load DLLs ------------------------------------------------

    static bool LoadLibraries()
    {
        api.hFTD3XX    = LoadLibraryA("FTD3XX.dll");
        api.hLeechCore = LoadLibraryA("leechcore.dll");
        api.hVmm       = LoadLibraryA("vmm.dll");

        if (!api.hVmm) {
            std::cerr << "[!] Failed to load vmm.dll  (err=" << GetLastError() << ")\n";
            return false;
        }
        if (!api.hLeechCore)
            std::cerr << "[!] leechcore.dll not found — FPGA setup will be skipped.\n";
        if (!api.hFTD3XX)
            std::cerr << "[!] FTD3XX.dll not found — FPGA USB may not work.\n";

        return true;
    }

    // ---- internal: resolve exports ------------------------------------------

    static bool ResolveExports()
    {
        auto V = [](HMODULE m, const char* fn) -> FARPROC {
            return m ? GetProcAddress(m, fn) : nullptr;
        };

        // Core (required)
        api.Initialize            = (fn_VMMDLL_Initialize)           V(api.hVmm, "VMMDLL_Initialize");
        api.Close                 = (fn_VMMDLL_Close)                V(api.hVmm, "VMMDLL_Close");
        api.PidGetFromName        = (fn_VMMDLL_PidGetFromName)       V(api.hVmm, "VMMDLL_PidGetFromName");
        api.MemReadEx             = (fn_VMMDLL_MemReadEx)            V(api.hVmm, "VMMDLL_MemReadEx");
        api.ProcessGetModuleBaseU = (fn_VMMDLL_ProcessGetModuleBaseU)V(api.hVmm, "VMMDLL_ProcessGetModuleBaseU");

        if (!api.Initialize || !api.Close || !api.PidGetFromName ||
            !api.MemReadEx  || !api.ProcessGetModuleBaseU)
        {
            std::cerr << "[!] vmm.dll loaded but critical exports are missing.\n";
            return false;
        }

        // Extended (optional — graceful fallback if missing)
        api.ConfigGet               = (fn_VMMDLL_ConfigGet)              V(api.hVmm, "VMMDLL_ConfigGet");
        api.ConfigSet               = (fn_VMMDLL_ConfigSet)              V(api.hVmm, "VMMDLL_ConfigSet");
        api.InitializePlugins       = (fn_VMMDLL_InitializePlugins)      V(api.hVmm, "VMMDLL_InitializePlugins");
        api.MemFree                 = (fn_VMMDLL_MemFree)                V(api.hVmm, "VMMDLL_MemFree");
        api.VfsListU                = (fn_VMMDLL_VfsListU)               V(api.hVmm, "VMMDLL_VfsListU");
        api.VfsReadW                = (fn_VMMDLL_VfsReadW)               V(api.hVmm, "VMMDLL_VfsReadW");
        api.Map_GetPhysMem          = (fn_VMMDLL_Map_GetPhysMem)         V(api.hVmm, "VMMDLL_Map_GetPhysMem");
        api.Map_GetModuleFromNameU  = (fn_VMMDLL_Map_GetModuleFromNameU) V(api.hVmm, "VMMDLL_Map_GetModuleFromNameU");

        // Scatter (optional)
        api.Scatter_Initialize    = (fn_VMMDLL_Scatter_Initialize)  V(api.hVmm, "VMMDLL_Scatter_Initialize");
        api.Scatter_PrepareEx     = (fn_VMMDLL_Scatter_PrepareEx)   V(api.hVmm, "VMMDLL_Scatter_PrepareEx");
        api.Scatter_ExecuteRead   = (fn_VMMDLL_Scatter_ExecuteRead) V(api.hVmm, "VMMDLL_Scatter_ExecuteRead");
        api.Scatter_Clear         = (fn_VMMDLL_Scatter_Clear)       V(api.hVmm, "VMMDLL_Scatter_Clear");
        api.Scatter_CloseHandle   = (fn_VMMDLL_Scatter_CloseHandle) V(api.hVmm, "VMMDLL_Scatter_CloseHandle");

        // LeechCore (optional)
        api.LcCreate  = (fn_LcCreate)  V(api.hLeechCore, "LcCreate");
        api.LcCommand = (fn_LcCommand) V(api.hLeechCore, "LcCommand");
        api.LcClose   = (fn_LcClose)   V(api.hLeechCore, "LcClose");

        return true;
    }

    // ---- internal: dump physical memory map from live handle -----------------

    static std::string GetMemMapPath()
    {
        return (std::filesystem::temp_directory_path() / "mmap.txt").string();
    }

    static bool DumpMemoryMapFromHandle(VMM_HANDLE handle)
    {
        if (!handle || !api.Map_GetPhysMem || !api.MemFree)
            return false;

        std::string mmap_path = GetMemMapPath();

        VMMDLL_MAP_PHYSMEM* pMap = nullptr;
        bool ok = false;

        if (api.Map_GetPhysMem(handle, &pMap) && pMap &&
            pMap->dwVersion == VMMDLL_MAP_PHYSMEM_VERSION && pMap->cMap > 0)
        {
            std::ofstream out(mmap_path);
            if (out.is_open())
            {
                for (DWORD i = 0; i < pMap->cMap; i++)
                {
                    out << std::hex
                        << pMap->pMap[i].pa << " "
                        << (pMap->pMap[i].pa + pMap->pMap[i].cb - 1)
                        << "\n";
                }
                out.close();
                ok = true;
                std::cout << "[+] Memory map dumped (" << std::dec << pMap->cMap << " regions)\n";
            }
        }

        if (pMap)
            api.MemFree(pMap);

        return ok;
    }

    // ---- internal: FPGA register cleanup ------------------------------------

    static bool SetFPGA()
    {
        if (!api.ConfigGet)
            return true;

        ULONG64 fpgaId = 0, vMajor = 0, vMinor = 0;
        api.ConfigGet(vmm_handle, LC_OPT_FPGA_FPGA_ID, &fpgaId);
        api.ConfigGet(vmm_handle, LC_OPT_FPGA_VERSION_MAJOR, &vMajor);
        api.ConfigGet(vmm_handle, LC_OPT_FPGA_VERSION_MINOR, &vMinor);

        std::cout << "[+] FPGA ID=" << fpgaId
                  << "  Firmware=" << vMajor << "." << vMinor << "\n";

        if ((vMajor >= 4) && ((vMajor >= 5) || (vMinor >= 7)))
        {
            if (api.LcCreate && api.LcCommand && api.LcClose)
            {
                BYTE config[1024] = {};
                *(DWORD*)(&config[0]) = 2;
                memcpy(&config[8], "existing", 9);

                HANDLE hLC = api.LcCreate(config);
                if (hLC)
                {
                    unsigned char abort_val[4] = { 0x10, 0x00, 0x10, 0x00 };
                    api.LcCommand(hLC,
                        LC_CMD_FPGA_CFGREGPCIE_MARKWR | 0x002,
                        4, abort_val, NULL, NULL);
                    api.LcClose(hLC);
                    std::cout << "[+] PCIe register auto-cleared.\n";
                }
                else
                {
                    std::cerr << "[!] Could not open LeechCore handle for FPGA setup.\n";
                }
            }
            else
            {
                std::cerr << "[!] LeechCore exports missing — FPGA register cleanup skipped.\n";
            }
        }

        return true;
    }

    // ---- internal: CR3 / DTB fix --------------------------------------------

    static bool FixCR3(const char* process_name)
    {
        if (!api.Map_GetModuleFromNameU || !api.InitializePlugins ||
            !api.VfsListU || !api.VfsReadW || !api.ConfigSet)
        {
            std::cerr << "[!] CR3 fix unavailable (vmm.dll missing required exports).\n";
            return false;
        }

        // Check if module resolution already works — no fix needed
        PVOID moduleEntry = nullptr;
        if (api.Map_GetModuleFromNameU(vmm_handle, process_id,
                (LPSTR)process_name, &moduleEntry, 0))
        {
            if (moduleEntry && api.MemFree) api.MemFree(moduleEntry);
            std::cout << "[+] Module found without CR3 fix.\n";
            return true;
        }

        std::cout << "[*] Module not found — attempting CR3/DTB fix...\n";

        if (!api.InitializePlugins(vmm_handle)) {
            std::cerr << "[!] VMMDLL_InitializePlugins failed.\n";
            return false;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        // Wait for procinfo plugin to finish scanning (30s timeout)
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        bool pluginReady = false;
        while (std::chrono::steady_clock::now() < deadline)
        {
            BYTE progress[4] = {};
            DWORD bytesRead = 0;
            auto nt = api.VfsReadW(vmm_handle,
                L"\\misc\\procinfo\\progress_percent.txt",
                progress, 3, &bytesRead, 0);

            if (nt == VMMDLL_STATUS_SUCCESS && atoi((char*)progress) == 100) {
                pluginReady = true;
                break;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        if (!pluginReady) {
            std::cerr << "[!] procinfo plugin did not finish (missing info.db / symsrv.dll / dbghelp.dll?)\n";
            return false;
        }

        // Query dtb.txt file size via VFS
        s_dtb_file_size = 0x80000;
        VMMDLL_VFS_FILELIST2 vfsFileList = {};
        vfsFileList.dwVersion = VMMDLL_VFS_FILELIST_VERSION;
        vfsFileList.pfnAddFile = VfsAddFileCb;
        api.VfsListU(vmm_handle, (LPSTR)"\\misc\\procinfo\\", &vfsFileList);

        // Read dtb.txt
        auto buffer = std::make_unique<BYTE[]>((size_t)s_dtb_file_size);
        DWORD bytesRead = 0;
        auto nt = api.VfsReadW(vmm_handle,
            L"\\misc\\procinfo\\dtb.txt",
            buffer.get(), (DWORD)(s_dtb_file_size - 1), &bytesRead, 0);

        if (nt != VMMDLL_STATUS_SUCCESS || bytesRead == 0) {
            std::cerr << "[!] Failed to read dtb.txt\n";
            return false;
        }

        // Parse DTB entries — collect candidates with PID 0 or matching name
        std::vector<uint64_t> candidates;
        std::string content((char*)buffer.get(), (size_t)bytesRead);
        std::istringstream iss(content);
        std::string line;
        std::string target(process_name);

        // Also match prefix (EPROCESS truncates names to ~14 chars)
        std::string targetPrefix = target.substr(0, 14);

        while (std::getline(iss, line))
        {
            uint32_t index = 0, pid = 0;
            uint64_t dtb = 0, kernelAddr = 0;
            std::string name;
            std::istringstream ls(line);

            if (ls >> std::hex >> index >> std::dec >> pid
                   >> std::hex >> dtb >> kernelAddr >> name)
            {
                if (pid == 0)
                    candidates.push_back(dtb);
                else if (target.find(name) != std::string::npos)
                    candidates.push_back(dtb);
                else {
                    // prefix match for truncated EPROCESS names
                    bool match = true;
                    size_t len = (name.size() < targetPrefix.size()) ? name.size() : targetPrefix.size();
                    if (len >= 3) {
                        for (size_t ci = 0; ci < len; ci++) {
                            if (tolower((unsigned char)name[ci]) != tolower((unsigned char)targetPrefix[ci])) {
                                match = false;
                                break;
                            }
                        }
                        if (match)
                            candidates.push_back(dtb);
                    }
                }
            }
        }

        std::cout << "[*] Trying " << candidates.size() << " DTB candidates...\n";

        for (auto dtb : candidates)
        {
            api.ConfigSet(vmm_handle, VMMDLL_OPT_PROCESS_DTB | process_id, dtb);
            moduleEntry = nullptr;
            if (api.Map_GetModuleFromNameU(vmm_handle, process_id,
                    (LPSTR)process_name, &moduleEntry, 0))
            {
                if (moduleEntry && api.MemFree) api.MemFree(moduleEntry);
                std::cout << "[+] CR3/DTB fixed!  DTB=0x"
                          << std::hex << dtb << std::dec << "\n";
                return true;
            }
        }

        std::cerr << "[!] Could not fix CR3/DTB — no valid DTB found.\n";
        return false;
    }

    // ---- public: init -------------------------------------------------------

    bool init()
    {
        if (!LoadLibraries())
            return false;

        if (!ResolveExports())
            return false;

        // Check for existing memory map (do NOT create a temp handle to dump one —
        // that opens the FPGA with different args and poisons the device state)
        std::string mmap_path = GetMemMapPath();
        bool hasMemMap = std::filesystem::exists(mmap_path);
        if (hasMemMap)
            std::cout << "[+] Reusing memory map: " << mmap_path << "\n";

        // Try init — with retries in case FPGA USB is still releasing from last run
        // Attempt order: with mmap → without mmap → wait+retry × 3
        int maxRetries = 5;
        for (int attempt = 0; attempt < maxRetries; attempt++)
        {
            LPCSTR args[8];
            int argc = 0;
            args[argc++] = "";
            args[argc++] = "-device";
            args[argc++] = "fpga://algo=0";
            args[argc++] = "-norefresh";

            if (attempt == 0 && hasMemMap) {
                args[argc++] = "-memmap";
                args[argc++] = mmap_path.c_str();
            }

            std::cout << "[*] VMMDLL_Initialize attempt " << (attempt + 1)
                      << "/" << maxRetries
                      << (attempt == 0 && hasMemMap ? " (with mmap)" : "") << "...\n";
            std::fflush(stdout);

            vmm_handle = api.Initialize((DWORD)argc, args);
            if (vmm_handle)
                break;

            if (attempt == 0 && hasMemMap) {
                std::cerr << "[!] Init failed with memory map — deleting stale mmap...\n";
                std::error_code ec;
                std::filesystem::remove(mmap_path, ec);
                hasMemMap = false;
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
            else if (attempt < maxRetries - 1) {
                int waitSec = (attempt + 1) * 2; // 2s, 4s, 6s, 8s
                std::cerr << "[!] Init failed — FPGA may still be releasing. Waiting "
                          << waitSec << "s before retry...\n";
                std::fflush(stderr);
                std::this_thread::sleep_for(std::chrono::seconds(waitSec));
            }
        }

        if (!vmm_handle) {
            std::cerr << "[!] VMMDLL_Initialize failed after " << maxRetries
                      << " attempts. Unplug and replug the FPGA, or restart PC.\n";
            return false;
        }

        ULONG64 fpgaDevId = 0;
        if (api.ConfigGet)
            api.ConfigGet(vmm_handle, LC_OPT_FPGA_DEVICE_ID, &fpgaDevId);
        std::cout << "[+] DMA device initialized  (Device ID: " << fpgaDevId << ")\n";

        SetFPGA();

        // Now that we have a live handle, dump the memory map for future runs
        if (!hasMemMap) {
            std::cout << "[*] Dumping memory map for future runs...\n";
            DumpMemoryMapFromHandle(vmm_handle);
        }

        return true;
    }

    // ---- public: shutdown ---------------------------------------------------

    void shutdown()
    {
        std::cout << "[*] Shutting down DMA...\n";

        // Reset FPGA PCIe registers BEFORE closing the VMM handle
        if (vmm_handle && api.LcCreate && api.LcCommand && api.LcClose)
        {
            BYTE config[1024] = {};
            *(DWORD*)(&config[0]) = 2;
            memcpy(&config[8], "existing", 9);

            HANDLE hLC = api.LcCreate(config);
            if (hLC)
            {
                unsigned char abort_val[4] = { 0x10, 0x00, 0x10, 0x00 };
                api.LcCommand(hLC,
                    LC_CMD_FPGA_CFGREGPCIE_MARKWR | 0x002,
                    4, abort_val, NULL, NULL);
                api.LcClose(hLC);
                std::cout << "[+] FPGA PCIe registers cleared.\n";
            }
        }

        // Close VMM handle first — this releases LeechCore's internal FPGA handle
        if (vmm_handle && api.Close) {
            api.Close(vmm_handle);
            vmm_handle = nullptr;
            std::cout << "[+] VMM handle closed.\n";
        }

        // Free DLLs — this releases the FTD3XX USB handle
        if (api.hVmm)       { FreeLibrary(api.hVmm);       api.hVmm = nullptr; }
        if (api.hLeechCore)  { FreeLibrary(api.hLeechCore);  api.hLeechCore = nullptr; }
        if (api.hFTD3XX)     { FreeLibrary(api.hFTD3XX);     api.hFTD3XX = nullptr; }

        // Reset all function pointers
        api = {};

        // Wait for USB device to fully release before the process exits
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        std::cout << "[+] DMA shutdown complete.\n";

        // Delete stale memory map — fresh one on next launch
        std::error_code ec;
        std::filesystem::remove(GetMemMapPath(), ec);
    }

    // ---- public: find process + CR3 fix ------------------------------------

    bool find_process(const char* exe_name)
    {
        if (!vmm_handle || !api.PidGetFromName)
            return false;

        DWORD pid = 0;
        if (!api.PidGetFromName(vmm_handle, (LPSTR)exe_name, &pid) || pid == 0)
            return false;

        process_id = pid;

        if (!FixCR3(exe_name))
            std::cerr << "[!] CR3 fix failed — memory reads may not work.\n";

        return true;
    }

    // ---- public: module base ------------------------------------------------

    uintptr_t GetBase()
    {
        if (!vmm_handle || !api.ProcessGetModuleBaseU || process_id == 0)
            return 0;

        base = api.ProcessGetModuleBaseU(vmm_handle, process_id,
            (LPSTR)"VALORANT-Win64-Shipping.exe");
        if (!base)
            base = api.ProcessGetModuleBaseU(vmm_handle, process_id,
                (LPSTR)"Valorant-Win64-Shipping.exe");
        return base;
    }

    // ---- public: read -------------------------------------------------------

    bool ReadRaw(uintptr_t address, void* buffer, size_t size)
    {
        if (!vmm_handle || !api.MemReadEx || process_id == 0)
            return false;

        DWORD cbRead = 0;
        return api.MemReadEx(vmm_handle, process_id, address,
            (PBYTE)buffer, (DWORD)size, &cbRead,
            VMM_FLAG_NOCACHE | VMM_FLAG_ZEROPAD_ON_FAIL) != FALSE;
    }

    // ---- public: scatter reads ---------------------------------------------

    VMMDLL_SCATTER_HANDLE CreateScatterHandle()
    {
        if (!api.Scatter_Initialize || !vmm_handle || process_id == 0)
            return nullptr;

        return api.Scatter_Initialize(vmm_handle, process_id, VMM_FLAG_NOCACHE);
    }

    void CloseScatterHandle(VMMDLL_SCATTER_HANDLE handle)
    {
        if (handle && api.Scatter_CloseHandle)
            api.Scatter_CloseHandle(handle);
    }

    bool AddScatterRead(VMMDLL_SCATTER_HANDLE handle, uintptr_t address, void* buffer, size_t size)
    {
        if (!handle || !api.Scatter_PrepareEx || !address || !buffer)
            return false;

        return api.Scatter_PrepareEx(handle, address, (DWORD)size,
            (PBYTE)buffer, nullptr) != FALSE;
    }

    void ExecuteScatterRead(VMMDLL_SCATTER_HANDLE handle)
    {
        if (!handle || !api.Scatter_ExecuteRead || !api.Scatter_Clear)
            return;

        api.Scatter_ExecuteRead(handle);
        api.Scatter_Clear(handle, process_id, VMM_FLAG_NOCACHE);
    }
}
