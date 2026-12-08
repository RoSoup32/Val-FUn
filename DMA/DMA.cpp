#include "DMA.h"
#include <sstream>
#include <fstream>
#include <filesystem>
#include <memory>
#include <thread>
#include <chrono>
#include <SetupAPI.h>
#include <devguid.h>
#include <cfgmgr32.h>
#pragma comment(lib, "setupapi.lib")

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
            std::cerr << "[!] FTD3XX.dll not found — USB device cycling unavailable.\n";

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

        // FTD3XX — USB device control (optional but critical for re-launch)
        api.FT_Create              = (fn_FT_Create)              V(api.hFTD3XX, "FT_Create");
        api.FT_Close               = (fn_FT_Close)               V(api.hFTD3XX, "FT_Close");
        api.FT_CycleDevicePort     = (fn_FT_CycleDevicePort)     V(api.hFTD3XX, "FT_CycleDevicePort");
        api.FT_ResetDevicePort     = (fn_FT_ResetDevicePort)     V(api.hFTD3XX, "FT_ResetDevicePort");
        api.FT_CreateDeviceInfoList = (fn_FT_CreateDeviceInfoList)V(api.hFTD3XX, "FT_CreateDeviceInfoList");
        api.FT_AbortPipe           = (fn_FT_AbortPipe)           V(api.hFTD3XX, "FT_AbortPipe");
        api.FT_SetPipeTimeout      = (fn_FT_SetPipeTimeout)      V(api.hFTD3XX, "FT_SetPipeTimeout");

        if (api.FT_Create && api.FT_Close && api.FT_CycleDevicePort)
            std::cout << "[+] FTD3XX USB control available — re-launch support enabled.\n";
        else
            std::cout << "[*] FTD3XX USB control not available — re-launch may require PC restart.\n";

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

    // ---- internal: Windows SetupDi USB device reset --------------------------
    //
    // When FTD3XX can't open the device (status 6 = FT_DEVICE_NOT_OPENED),
    // it means the previous process left a stale USB handle at the kernel level.
    // FT_CycleDevicePort needs an open handle, so it can't help us.
    //
    // The fix: use Windows SetupDi API to disable and re-enable the USB device.
    // This is the same as right-clicking in Device Manager → Disable → Enable.
    // It forces the kernel USB driver to fully tear down and rebuild the device,
    // clearing all stale handles and pipe state.
    //
    // We search for FTDI devices by their known VID/PID hardware IDs.
    //

    static bool ResetUSBDeviceViaSetupDi()
    {
        // FTDI USB3 VID/PID strings to match in hardware IDs
        // Common FPGA DMA boards use FTDI FT601 (0403:601F) or FT600 (0403:601E)
        const char* ftdiMatches[] = {
            "VID_0403&PID_601F",   // FT601 (most common DMA FPGA)
            "VID_0403&PID_601E",   // FT600
            "VID_0403",            // any FTDI device as last resort
        };

        // Get all USB devices
        HDEVINFO devInfo = SetupDiGetClassDevsA(
            nullptr, "USB", nullptr,
            DIGCF_ALLCLASSES | DIGCF_PRESENT);

        if (devInfo == INVALID_HANDLE_VALUE)
        {
            std::cerr << "[!] SetupDiGetClassDevs failed (err=" << GetLastError() << ")\n";
            return false;
        }

        SP_DEVINFO_DATA devData = {};
        devData.cbSize = sizeof(devData);
        bool found = false;

        for (DWORD i = 0; SetupDiEnumDeviceInfo(devInfo, i, &devData); i++)
        {
            // Get hardware ID string
            char hwId[512] = {};
            if (!SetupDiGetDeviceRegistryPropertyA(
                    devInfo, &devData, SPDRP_HARDWAREID,
                    nullptr, (PBYTE)hwId, sizeof(hwId) - 1, nullptr))
                continue;

            // Check if this is an FTDI device
            bool isFTDI = false;
            for (const char* match : ftdiMatches)
            {
                if (strstr(hwId, match))
                {
                    isFTDI = true;
                    break;
                }
            }

            if (!isFTDI)
                continue;

            std::cout << "[*] Found FTDI USB device: " << hwId << "\n";
            found = true;

            // Disable the device
            SP_PROPCHANGE_PARAMS params = {};
            params.ClassInstallHeader.cbSize = sizeof(SP_CLASSINSTALL_HEADER);
            params.ClassInstallHeader.InstallFunction = DIF_PROPERTYCHANGE;
            params.StateChange = DICS_DISABLE;
            params.Scope = DICS_FLAG_CONFIGSPECIFIC;
            params.HwProfile = 0;

            if (!SetupDiSetClassInstallParamsA(devInfo, &devData,
                    &params.ClassInstallHeader, sizeof(params)))
            {
                std::cerr << "[!] SetupDi disable params failed (err=" << GetLastError() << ")\n";
                continue;
            }

            if (!SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, devInfo, &devData))
            {
                DWORD err = GetLastError();
                // ERROR_IN_WOW64 (0xE0000235) or access denied means we need admin
                std::cerr << "[!] SetupDi disable failed (err=" << err << ")\n";
                if (err == ERROR_ACCESS_DENIED)
                    std::cerr << "    Run as Administrator for USB device reset.\n";
                continue;
            }

            std::cout << "[+] FTDI device disabled.\n";
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            // Re-enable the device
            params.StateChange = DICS_ENABLE;
            SetupDiSetClassInstallParamsA(devInfo, &devData,
                &params.ClassInstallHeader, sizeof(params));

            if (SetupDiCallClassInstaller(DIF_PROPERTYCHANGE, devInfo, &devData))
            {
                std::cout << "[+] FTDI device re-enabled — USB state fully reset.\n";
            }
            else
            {
                std::cerr << "[!] SetupDi re-enable failed (err=" << GetLastError()
                          << ") — device may need manual enable in Device Manager.\n";
            }

            break; // only reset the first FTDI device found
        }

        SetupDiDestroyDeviceInfoList(devInfo);

        if (!found)
            std::cout << "[*] No FTDI USB device found in Device Manager.\n";

        return found;
    }

    // ---- internal: FTD3XX USB device cycling --------------------------------
    //
    // Primary method: FT_CycleDevicePort (needs an open FTD3XX handle).
    // Fallback: SetupDi disable/enable (works even when handle is locked).
    //

    static bool CycleUSBDevice()
    {
        // Try FTD3XX method first (cleanest when it works)
        if (api.FT_Create && api.FT_Close && api.FT_CycleDevicePort)
        {
            if (api.FT_CreateDeviceInfoList)
            {
                DWORD numDevs = 0;
                FT_STATUS st = api.FT_CreateDeviceInfoList(&numDevs);
                if (st != FT_OK || numDevs == 0)
                {
                    std::cout << "[*] No FTDI devices found — nothing to cycle.\n";
                    return false;
                }
                std::cout << "[*] Found " << numDevs << " FTDI device(s).\n";
            }

            HANDLE ftHandle = nullptr;
            DWORD devIndex = 0;
            FT_STATUS st = api.FT_Create(&devIndex, FT_OPEN_BY_INDEX, &ftHandle);

            if (st == FT_OK && ftHandle)
            {
                // FTD3XX handle opened — use the clean cycle method
                if (api.FT_AbortPipe)
                {
                    api.FT_AbortPipe(ftHandle, 0x82);
                    api.FT_AbortPipe(ftHandle, 0x02);
                }

                st = api.FT_CycleDevicePort(ftHandle);
                if (st == FT_OK)
                {
                    std::cout << "[+] USB device port cycled via FTD3XX.\n";
                    api.FT_Close(ftHandle);
                    return true;
                }

                // CycleDevicePort failed, try reset
                if (api.FT_ResetDevicePort)
                {
                    st = api.FT_ResetDevicePort(ftHandle);
                    if (st == FT_OK)
                    {
                        std::cout << "[+] USB device port reset via FTD3XX.\n";
                        api.FT_Close(ftHandle);
                        return true;
                    }
                }

                api.FT_Close(ftHandle);
                std::cerr << "[!] FTD3XX cycle/reset failed — falling back to SetupDi.\n";
            }
            else
            {
                // FT_Create failed (status 6 = handle locked by previous run)
                // This is THE case we need SetupDi for
                std::cout << "[*] FT_Create failed (st=" << st
                          << ") — USB handle locked, using SetupDi reset.\n";
            }
        }
        else
        {
            std::cout << "[*] FTD3XX cycling not available — using SetupDi reset.\n";
        }

        // Fallback: Windows Device Manager level reset (disable + re-enable)
        // This works even when the FTD3XX handle is locked by a dead process
        return ResetUSBDeviceViaSetupDi();
    }

    // Wait for the FTDI device to re-appear after cycling
    static bool WaitForDevice(int timeoutMs = 8000)
    {
        if (!api.FT_CreateDeviceInfoList)
            return true; // can't check, assume it's there

        auto start = std::chrono::steady_clock::now();
        int pollCount = 0;

        while (true)
        {
            auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();

            if (elapsed >= timeoutMs)
            {
                std::cerr << "[!] Timeout waiting for FTDI device to re-appear.\n";
                return false;
            }

            DWORD numDevs = 0;
            FT_STATUS st = api.FT_CreateDeviceInfoList(&numDevs);
            if (st == FT_OK && numDevs > 0)
            {
                if (pollCount > 0) // only print if we actually waited
                    std::cout << "[+] FTDI device re-appeared after "
                              << elapsed << "ms.\n";
                return true;
            }

            pollCount++;
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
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

        // Pre-init: try to cycle the USB device in case it's stuck from a previous run.
        // This is what prevents the "works once, restart PC" problem.
        // If the device is clean (first run after boot), this harmlessly fails.
        std::cout << "[*] Checking FPGA USB state...\n";
        if (CycleUSBDevice())
        {
            // Device was cycled — wait for it to re-enumerate on the USB bus
            std::cout << "[*] Waiting for FPGA to re-enumerate...\n";
            std::this_thread::sleep_for(std::chrono::seconds(3));
            WaitForDevice(8000);
        }

        // Check for existing memory map
        std::string mmap_path = GetMemMapPath();
        bool hasMemMap = std::filesystem::exists(mmap_path);
        if (hasMemMap)
            std::cout << "[+] Reusing memory map: " << mmap_path << "\n";

        // Try init — with retries in case FPGA USB is still settling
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
                // On retry, try cycling USB again — the device might need another kick
                std::cerr << "[!] Init failed — attempting USB device reset...\n";
                std::fflush(stderr);

                if (CycleUSBDevice())
                {
                    std::cout << "[*] Waiting for re-enumeration...\n";
                    std::this_thread::sleep_for(std::chrono::seconds(3));
                    WaitForDevice(8000);
                }
                else
                {
                    // No cycling available, just wait
                    int waitSec = (attempt + 1) * 2;
                    std::cerr << "[!] Waiting " << waitSec << "s before retry...\n";
                    std::fflush(stderr);
                    std::this_thread::sleep_for(std::chrono::seconds(waitSec));
                }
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
    //
    // Shutdown order is critical for allowing re-launch without PC restart:
    //   1. Clear FPGA PCIe registers (abort pending DMA transactions)
    //   2. Close VMM handle (this internally closes LeechCore → FTD3XX)
    //   3. Wait for internal cleanup to finish
    //   4. Cycle USB device port (force FTDI chip to re-enumerate)
    //   5. Wait for USB re-enumeration
    //   6. Free DLLs
    //   7. Delete stale memory map
    //

    void shutdown()
    {
        std::cout << "[*] Shutting down DMA...\n";

        // Step 1: Clear FPGA PCIe registers through the existing VMM connection.
        // This aborts any pending TLP transactions on the FPGA's DMA engine.
        // We use the "existing" LeechCore connection so we don't open a new USB pipe.
        if (vmm_handle && api.LcCreate && api.LcCommand && api.LcClose)
        {
            BYTE config[1024] = {};
            *(DWORD*)(&config[0]) = 2;
            memcpy(&config[8], "existing", 9);

            HANDLE hLC = api.LcCreate(config);
            if (hLC)
            {
                // Write abort to multiple PCIe config registers to be thorough
                unsigned char abort_val[4] = { 0x10, 0x00, 0x10, 0x00 };
                api.LcCommand(hLC,
                    LC_CMD_FPGA_CFGREGPCIE_MARKWR | 0x002,
                    4, abort_val, NULL, NULL);

                // Also clear register 0x000 — some FPGA firmwares need both
                unsigned char clear_val[4] = { 0x00, 0x00, 0x00, 0x00 };
                api.LcCommand(hLC,
                    LC_CMD_FPGA_CFGREGPCIE_MARKWR | 0x000,
                    4, clear_val, NULL, NULL);

                api.LcClose(hLC);
                std::cout << "[+] FPGA PCIe registers cleared.\n";
            }
        }

        // Step 2: Close VMM handle — this releases LeechCore's internal FPGA handle
        // and LeechCore releases FTD3XX's USB pipe. This MUST happen before we
        // touch FTD3XX directly.
        if (vmm_handle && api.Close) {
            api.Close(vmm_handle);
            vmm_handle = nullptr;
            std::cout << "[+] VMM handle closed.\n";
        }

        // Step 3: Wait for the VMM/LeechCore/FTD3XX internal cleanup to finish.
        // The USB driver needs time to process the pipe close at the kernel level.
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));

        // Step 4: Cycle the USB device port. This is the critical step —
        // it tells the FTDI chip to electrically disconnect and reconnect on the
        // USB bus. This clears ALL stale state in the FTD3XX driver and the chip.
        // Without this, the next VMMDLL_Initialize fails because the driver thinks
        // the device is still in use.
        bool cycled = CycleUSBDevice();

        // Step 5: Wait for USB re-enumeration (the device disappears and comes back)
        if (cycled)
        {
            std::cout << "[*] Waiting for USB re-enumeration...\n";
            std::this_thread::sleep_for(std::chrono::seconds(3));
            WaitForDevice(8000);
        }
        else
        {
            // Cycling wasn't available or failed — longer wait as fallback
            std::this_thread::sleep_for(std::chrono::milliseconds(2000));
        }

        // Step 6: Free DLLs — safe now because all handles are released
        if (api.hVmm)       { FreeLibrary(api.hVmm);       api.hVmm = nullptr; }
        if (api.hLeechCore)  { FreeLibrary(api.hLeechCore);  api.hLeechCore = nullptr; }
        if (api.hFTD3XX)     { FreeLibrary(api.hFTD3XX);     api.hFTD3XX = nullptr; }

        // Reset all function pointers
        api = {};
        process_id = 0;
        base = 0;

        std::cout << "[+] DMA shutdown complete.\n";

        // Step 7: Delete stale memory map — fresh one on next launch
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
