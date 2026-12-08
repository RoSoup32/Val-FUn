#pragma once
#include <Windows.h>
#include <cstdint>
#include <string>
#include <iostream>
#include <vector>

/*
 *  DMA memory-read layer via vmm.dll (MemProcFS / LeechCore).
 *  Dynamically loads VMMDLL + LeechCore + FTD3XX exports.
 *  Implements: memory map dump, FPGA register cleanup, CR3/DTB fix,
 *              scatter reads, and USB device cycling for clean re-init.
 */

typedef HANDLE VMM_HANDLE;
typedef HANDLE VMMDLL_SCATTER_HANDLE;

// ---- VMMDLL function typedefs -----------------------------------------------

typedef VMM_HANDLE(__stdcall* fn_VMMDLL_Initialize)(DWORD argc, LPCSTR argv[]);
typedef VOID(__stdcall* fn_VMMDLL_Close)(VMM_HANDLE hVMM);
typedef BOOL(__stdcall* fn_VMMDLL_PidGetFromName)(VMM_HANDLE hVMM, LPSTR szProcName, PDWORD pdwPID);
typedef BOOL(__stdcall* fn_VMMDLL_MemReadEx)(VMM_HANDLE hVMM, DWORD dwPID, ULONG64 qwA, PBYTE pb, DWORD cb, PDWORD pcbReadOpt, ULONG64 flags);
typedef ULONG64(__stdcall* fn_VMMDLL_ProcessGetModuleBaseU)(VMM_HANDLE hVMM, DWORD dwPID, LPSTR uszModuleName);
typedef BOOL(__stdcall* fn_VMMDLL_ConfigGet)(VMM_HANDLE hVMM, ULONG64 fOption, PULONG64 pqwValue);
typedef BOOL(__stdcall* fn_VMMDLL_ConfigSet)(VMM_HANDLE hVMM, ULONG64 fOption, ULONG64 qwValue);
typedef BOOL(__stdcall* fn_VMMDLL_InitializePlugins)(VMM_HANDLE hVMM);
typedef VOID(__stdcall* fn_VMMDLL_MemFree)(PVOID pvMem);

// VFS
typedef DWORD VMMDLL_STATUS;
#define VMMDLL_STATUS_SUCCESS   ((DWORD)0x00000000L)

typedef VOID(* fn_VFS_ADD_FILE_CB)(HANDLE h, LPCSTR uszName, ULONG64 cb, PVOID pExInfo);
typedef VOID(* fn_VFS_ADD_DIR_CB)(HANDLE h, LPCSTR uszName, PVOID pExInfo);

#define VMMDLL_VFS_FILELIST_VERSION     2

struct VMMDLL_VFS_FILELIST2 {
    DWORD dwVersion;
    HANDLE h;
    fn_VFS_ADD_DIR_CB pfnAddDirectory;
    fn_VFS_ADD_FILE_CB pfnAddFile;
};

typedef BOOL(__stdcall* fn_VMMDLL_VfsListU)(VMM_HANDLE hVMM, LPSTR uszPath, VMMDLL_VFS_FILELIST2* pFileList);
typedef VMMDLL_STATUS(__stdcall* fn_VMMDLL_VfsReadW)(VMM_HANDLE hVMM, LPCWSTR wszFileName, PBYTE pb, DWORD cb, PDWORD pcbRead, ULONG64 cbOffset);

// Physical memory map
#define VMMDLL_MAP_PHYSMEM_VERSION      2

struct VMMDLL_MAP_PHYSMEM_ENTRY {
    ULONG64 pa;
    ULONG64 cb;
};

struct VMMDLL_MAP_PHYSMEM {
    DWORD dwVersion;
    DWORD _Reserved1[5];
    DWORD cMap;
    DWORD _Reserved2;
    VMMDLL_MAP_PHYSMEM_ENTRY pMap[1];
};

typedef BOOL(__stdcall* fn_VMMDLL_Map_GetPhysMem)(VMM_HANDLE hVMM, VMMDLL_MAP_PHYSMEM** ppMap);
typedef BOOL(__stdcall* fn_VMMDLL_Map_GetModuleFromNameU)(VMM_HANDLE hVMM, DWORD dwPID, LPSTR uszModuleName, PVOID* ppEntry, DWORD flags);

// Scatter
typedef VMMDLL_SCATTER_HANDLE(__stdcall* fn_VMMDLL_Scatter_Initialize)(VMM_HANDLE hVMM, DWORD dwPID, DWORD flags);
typedef BOOL(__stdcall* fn_VMMDLL_Scatter_PrepareEx)(VMMDLL_SCATTER_HANDLE hS, ULONG64 va, DWORD cb, PBYTE pb, PDWORD pcbRead);
typedef BOOL(__stdcall* fn_VMMDLL_Scatter_ExecuteRead)(VMMDLL_SCATTER_HANDLE hS);
typedef BOOL(__stdcall* fn_VMMDLL_Scatter_Clear)(VMMDLL_SCATTER_HANDLE hS, DWORD dwPID, DWORD flags);
typedef VOID(__stdcall* fn_VMMDLL_Scatter_CloseHandle)(VMMDLL_SCATTER_HANDLE hS);

// ---- config constants -------------------------------------------------------

#define VMMDLL_OPT_PROCESS_DTB          0x4000000100000000ULL
#define LC_OPT_FPGA_FPGA_ID             0x0300000100000000ULL
#define LC_OPT_FPGA_DEVICE_ID           0x0300000200000000ULL
#define LC_OPT_FPGA_VERSION_MAJOR       0x0300000300000000ULL
#define LC_OPT_FPGA_VERSION_MINOR       0x0300000400000000ULL

#define VMM_FLAG_NOCACHE                0x0001
#define VMM_FLAG_ZEROPAD_ON_FAIL        0x0002

#define LC_CMD_FPGA_CFGREGPCIE_MARKWR   0x0000000400000000ULL

// ---- LeechCore function typedefs -------------------------------------------

typedef HANDLE(__stdcall* fn_LcCreate)(PVOID pLcConfig);
typedef BOOL(__stdcall* fn_LcCommand)(HANDLE hLC, ULONG64 fOption, DWORD cbDataIn, PBYTE pbDataIn, PBYTE* ppbDataOut, PDWORD pcbDataOut);
typedef VOID(__stdcall* fn_LcClose)(HANDLE hLC);

// ---- FTD3XX function typedefs (USB device control) -------------------------

typedef ULONG FT_STATUS;
#define FT_OK   0

// FT_Create flags
#define FT_OPEN_BY_INDEX        0
#define FT_OPEN_BY_SERIAL      1
#define FT_OPEN_BY_DESCRIPTION 2

typedef FT_STATUS(__stdcall* fn_FT_Create)(PVOID pvArg, DWORD dwFlags, HANDLE* pftHandle);
typedef FT_STATUS(__stdcall* fn_FT_Close)(HANDLE ftHandle);
typedef FT_STATUS(__stdcall* fn_FT_CycleDevicePort)(HANDLE ftHandle);
typedef FT_STATUS(__stdcall* fn_FT_ResetDevicePort)(HANDLE ftHandle);
typedef FT_STATUS(__stdcall* fn_FT_CreateDeviceInfoList)(LPDWORD lpdwNumDevs);
typedef FT_STATUS(__stdcall* fn_FT_AbortPipe)(HANDLE ftHandle, UCHAR ucPipeID);
typedef FT_STATUS(__stdcall* fn_FT_SetPipeTimeout)(HANDLE ftHandle, UCHAR ucPipeID, DWORD dwTimeoutMS);

// ---- runtime vtable --------------------------------------------------------

struct VmmApi {
    HMODULE hVmm       = nullptr;
    HMODULE hLeechCore = nullptr;
    HMODULE hFTD3XX    = nullptr;

    // Core
    fn_VMMDLL_Initialize              Initialize = nullptr;
    fn_VMMDLL_Close                   Close = nullptr;
    fn_VMMDLL_PidGetFromName          PidGetFromName = nullptr;
    fn_VMMDLL_MemReadEx               MemReadEx = nullptr;
    fn_VMMDLL_ProcessGetModuleBaseU   ProcessGetModuleBaseU = nullptr;
    fn_VMMDLL_ConfigGet               ConfigGet = nullptr;
    fn_VMMDLL_ConfigSet               ConfigSet = nullptr;
    fn_VMMDLL_InitializePlugins       InitializePlugins = nullptr;
    fn_VMMDLL_MemFree                 MemFree = nullptr;

    // VFS (for CR3 fix)
    fn_VMMDLL_VfsListU                VfsListU = nullptr;
    fn_VMMDLL_VfsReadW                VfsReadW = nullptr;

    // Physical memory map
    fn_VMMDLL_Map_GetPhysMem          Map_GetPhysMem = nullptr;

    // Module (for CR3 fix validation)
    fn_VMMDLL_Map_GetModuleFromNameU  Map_GetModuleFromNameU = nullptr;

    // Scatter reads
    fn_VMMDLL_Scatter_Initialize      Scatter_Initialize = nullptr;
    fn_VMMDLL_Scatter_PrepareEx       Scatter_PrepareEx = nullptr;
    fn_VMMDLL_Scatter_ExecuteRead     Scatter_ExecuteRead = nullptr;
    fn_VMMDLL_Scatter_Clear           Scatter_Clear = nullptr;
    fn_VMMDLL_Scatter_CloseHandle     Scatter_CloseHandle = nullptr;

    // LeechCore
    fn_LcCreate                       LcCreate = nullptr;
    fn_LcCommand                      LcCommand = nullptr;
    fn_LcClose                        LcClose = nullptr;

    // FTD3XX (USB device control)
    fn_FT_Create                      FT_Create = nullptr;
    fn_FT_Close                       FT_Close = nullptr;
    fn_FT_CycleDevicePort             FT_CycleDevicePort = nullptr;
    fn_FT_ResetDevicePort             FT_ResetDevicePort = nullptr;
    fn_FT_CreateDeviceInfoList        FT_CreateDeviceInfoList = nullptr;
    fn_FT_AbortPipe                   FT_AbortPipe = nullptr;
    fn_FT_SetPipeTimeout              FT_SetPipeTimeout = nullptr;
};

// ---- public interface -------------------------------------------------------

namespace km
{
    inline VMM_HANDLE   vmm_handle = nullptr;
    inline VmmApi       api = {};
    inline DWORD        process_id = 0;
    inline uintptr_t    base = 0;

    bool init();
    void shutdown();
    bool find_process(const char* exe_name);
    uintptr_t GetBase();
    bool ReadRaw(uintptr_t address, void* buffer, size_t size);

    template<typename T>
    inline T RPM(uintptr_t address) {
        T val{};
        ReadRaw(address, &val, sizeof(T));
        return val;
    }

    template<typename T>
    inline void RPMARRAY(uintptr_t address, T* arr, size_t count) {
        ReadRaw(address, arr, sizeof(T) * count);
    }

    // Scatter read support — returns nullptr if unavailable
    VMMDLL_SCATTER_HANDLE CreateScatterHandle();
    void CloseScatterHandle(VMMDLL_SCATTER_HANDLE handle);
    bool AddScatterRead(VMMDLL_SCATTER_HANDLE handle, uintptr_t address, void* buffer, size_t size);
    void ExecuteScatterRead(VMMDLL_SCATTER_HANDLE handle);

    template<typename T>
    inline bool AddScatterRead(VMMDLL_SCATTER_HANDLE handle, uintptr_t address, T* buffer) {
        return AddScatterRead(handle, address, reinterpret_cast<void*>(buffer), sizeof(T));
    }
}
