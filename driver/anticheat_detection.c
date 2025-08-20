//
// NetQoS Driver - Anti-Cheat Detection and Compatibility Mode
// Automatic detection of anti-cheat software and graceful fallback to compatibility mode
// Supports EAC, Vanguard, BattlEye, and other major anti-cheat systems
//

#include "netqos_common.h"

//
// Anti-cheat detection constants
//
#define ANTICHEAT_DRIVER_SCAN_INTERVAL  30000000    // 30 seconds in 100ns units
#define ANTICHEAT_PROCESS_SCAN_INTERVAL 10000000    // 10 seconds in 100ns units
#define ANTICHEAT_MAX_DRIVER_NAME_LEN   128
#define ANTICHEAT_MAX_PROCESS_NAME_LEN  64

//
// Known anti-cheat signatures
//
typedef struct _ANTICHEAT_SIGNATURE {
    PWSTR DriverName;           // Driver file name or service name
    PWSTR ProcessName;          // Process name
    PWSTR DisplayName;          // Human-readable name
    BOOLEAN RequiresCompatMode; // Whether this anti-cheat requires compat mode
    BOOLEAN IsIntrusive;        // Whether this anti-cheat is particularly intrusive
} ANTICHEAT_SIGNATURE, *PANTICHEAT_SIGNATURE;

//
// Anti-cheat detection state
//
typedef struct _ANTICHEAT_DETECTION_STATE {
    BOOLEAN DetectionEnabled;
    BOOLEAN CompatModeActive;
    LARGE_INTEGER LastDriverScan;
    LARGE_INTEGER LastProcessScan;
    WCHAR DetectedAntiCheat[64];
    BOOLEAN UserNotified;
    
    // Load image notification
    PVOID LoadImageCallbackHandle;
    
    // Statistics
    UINT32 TotalScans;
    UINT32 DriversScanned;
    UINT32 ProcessesScanned;
    UINT32 AntiCheatDetections;
    
} ANTICHEAT_DETECTION_STATE, *PANTICHEAT_DETECTION_STATE;

//
// Global anti-cheat detection state
//
static ANTICHEAT_DETECTION_STATE g_AntiCheatState = {0};

//
// Known anti-cheat signatures database
//
static ANTICHEAT_SIGNATURE g_AntiCheatSignatures[] = {
    // EasyAntiCheat
    {L"EasyAntiCheat", L"EasyAntiCheat.exe", L"EasyAntiCheat", TRUE, TRUE},
    {L"EACService", L"EACService.exe", L"EasyAntiCheat Service", TRUE, TRUE},
    {L"eac_launcher", L"eac_launcher.exe", L"EasyAntiCheat Launcher", TRUE, FALSE},
    
    // Riot Vanguard
    {L"vgk", L"vgtray.exe", L"Riot Vanguard", TRUE, TRUE},
    {L"vgc", L"vgc.exe", L"Riot Vanguard Core", TRUE, TRUE},
    {L"RiotVanguard", NULL, L"Riot Vanguard Service", TRUE, TRUE},
    
    // BattlEye
    {L"BEDaisy", L"BEService.exe", L"BattlEye", TRUE, TRUE},
    {L"BEService", L"BEService.exe", L"BattlEye Service", TRUE, TRUE},
    {L"BattlEye", NULL, L"BattlEye Driver", TRUE, TRUE},
    
    // Steam VAC
    {L"VAC", NULL, L"Valve Anti-Cheat", FALSE, FALSE},
    {L"steamservice", L"steamservice.exe", L"Steam Service", FALSE, FALSE},
    
    // Other anti-cheat systems
    {L"FACEIT", L"faceit.exe", L"FACEIT Anti-Cheat", TRUE, FALSE},
    {L"ESEADriver2", L"ESEA Client.exe", L"ESEA Anti-Cheat", TRUE, TRUE},
    {L"PnkBstrA", L"PnkBstrA.exe", L"PunkBuster", FALSE, FALSE},
    {L"PnkBstrB", L"PnkBstrB.exe", L"PunkBuster", FALSE, FALSE},
    
    // Hypervisor detection (often used by anti-cheat)
    {L"hvix64", NULL, L"Hypervisor Detection", FALSE, FALSE},
    {L"VBoxGuest", NULL, L"VirtualBox Guest", FALSE, FALSE},
    {L"vmware", NULL, L"VMware Tools", FALSE, FALSE},
    
    // End marker
    {NULL, NULL, NULL, FALSE, FALSE}
};

//
// Load image notification callback
//
VOID NTAPI
NetQoSLoadImageNotifyCallback(
    _In_opt_ PUNICODE_STRING FullImageName,
    _In_ HANDLE ProcessId,
    _In_ PIMAGE_INFO ImageInfo
)
{
    UNREFERENCED_PARAMETER(ProcessId);
    UNREFERENCED_PARAMETER(ImageInfo);
    
    if (FullImageName == NULL || FullImageName->Buffer == NULL) {
        return;
    }
    
    // Quick scan of loaded image name
    for (UINT32 i = 0; g_AntiCheatSignatures[i].DriverName != NULL; i++) {
        PANTICHEAT_SIGNATURE sig = &g_AntiCheatSignatures[i];
        
        if (sig->DriverName != NULL) {
            // Check if the loaded image matches an anti-cheat signature
            if (wcsstr(FullImageName->Buffer, sig->DriverName) != NULL) {
                NetQoSDbgPrint("Anti-cheat driver detected via load callback: %ws (%ws)", 
                               sig->DisplayName, FullImageName->Buffer);
                
                // Log detection
                NetQoSEtwLogAntiCheatDetected(sig->DisplayName, sig->RequiresCompatMode);
                
                if (sig->RequiresCompatMode && !g_AntiCheatState.CompatModeActive) {
                    NetQoSActivateCompatibilityMode(sig->DisplayName);
                }
                
                g_AntiCheatState.AntiCheatDetections++;
                break;
            }
        }
    }
}

//
// Initialize anti-cheat detection
//
NTSTATUS
NetQoSInitializeAntiCheatDetection(
    VOID
)
{
    NTSTATUS status;
    
    NetQoSDbgPrint("Initializing anti-cheat detection");
    
    RtlZeroMemory(&g_AntiCheatState, sizeof(g_AntiCheatState));
    g_AntiCheatState.DetectionEnabled = TRUE;
    
    KeQuerySystemTime(&g_AntiCheatState.LastDriverScan);
    KeQuerySystemTime(&g_AntiCheatState.LastProcessScan);
    
    // Register load image notification
    status = PsSetLoadImageNotifyRoutine(NetQoSLoadImageNotifyCallback);
    if (NT_SUCCESS(status)) {
        g_AntiCheatState.LoadImageCallbackHandle = NetQoSLoadImageNotifyCallback;
        NetQoSDbgPrint("Load image notification registered");
    } else {
        NetQoSDbgPrint("Failed to register load image notification: 0x%08X", status);
        // Continue without load image notifications
    }
    
    // Perform initial scan
    NetQoSPerformAntiCheatScan();
    
    return STATUS_SUCCESS;
}

//
// Cleanup anti-cheat detection
//
VOID
NetQoSCleanupAntiCheatDetection(
    VOID
)
{
    if (g_AntiCheatState.LoadImageCallbackHandle != NULL) {
        PsRemoveLoadImageNotifyRoutine(NetQoSLoadImageNotifyCallback);
        g_AntiCheatState.LoadImageCallbackHandle = NULL;
    }
    
    NetQoSDbgPrint("Anti-cheat detection cleaned up");
}

//
// Scan for anti-cheat drivers in system
//
NTSTATUS
NetQoSScanAntiCheatDrivers(
    VOID
)
{
    NTSTATUS status;
    ULONG bufferSize = 0;
    PSYSTEM_MODULE_INFORMATION moduleInfo = NULL;
    
    // Get required buffer size
    status = ZwQuerySystemInformation(SystemModuleInformation, NULL, 0, &bufferSize);
    if (status != STATUS_INFO_LENGTH_MISMATCH) {
        return status;
    }
    
    // Allocate buffer
    moduleInfo = ExAllocatePool2(POOL_FLAG_NON_PAGED, bufferSize, NETQOS_TAG_GENERAL);
    if (moduleInfo == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Get module information
    status = ZwQuerySystemInformation(SystemModuleInformation, moduleInfo, bufferSize, &bufferSize);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(moduleInfo, NETQOS_TAG_GENERAL);
        return status;
    }
    
    // Scan loaded modules
    for (ULONG i = 0; i < moduleInfo->Count; i++) {
        PSYSTEM_MODULE_ENTRY module = &moduleInfo->Module[i];
        PCHAR moduleName = (PCHAR)module->FullPathName + module->OffsetToFileName;
        
        // Convert to wide string for comparison
        WCHAR wideModuleName[ANTICHEAT_MAX_DRIVER_NAME_LEN];
        ANSI_STRING ansiString;
        UNICODE_STRING unicodeString;
        
        RtlInitAnsiString(&ansiString, moduleName);
        unicodeString.Buffer = wideModuleName;
        unicodeString.MaximumLength = sizeof(wideModuleName);
        
        status = RtlAnsiStringToUnicodeString(&unicodeString, &ansiString, FALSE);
        if (NT_SUCCESS(status)) {
            // Check against known signatures
            for (UINT32 j = 0; g_AntiCheatSignatures[j].DriverName != NULL; j++) {
                PANTICHEAT_SIGNATURE sig = &g_AntiCheatSignatures[j];
                
                if (sig->DriverName != NULL) {
                    if (wcsstr(wideModuleName, sig->DriverName) != NULL) {
                        NetQoSDbgPrint("Anti-cheat driver detected: %ws (%s)", 
                                       sig->DisplayName, moduleName);
                        
                        // Log detection
                        NetQoSEtwLogAntiCheatDetected(sig->DisplayName, sig->RequiresCompatMode);
                        
                        if (sig->RequiresCompatMode && !g_AntiCheatState.CompatModeActive) {
                            wcscpy_s(g_AntiCheatState.DetectedAntiCheat, 
                                    sizeof(g_AntiCheatState.DetectedAntiCheat) / sizeof(WCHAR),
                                    sig->DisplayName);
                            NetQoSActivateCompatibilityMode(sig->DisplayName);
                        }
                        
                        g_AntiCheatState.AntiCheatDetections++;
                    }
                }
            }
        }
        
        g_AntiCheatState.DriversScanned++;
    }
    
    ExFreePoolWithTag(moduleInfo, NETQOS_TAG_GENERAL);
    return STATUS_SUCCESS;
}

//
// Scan for anti-cheat processes
//
NTSTATUS
NetQoSScanAntiCheatProcesses(
    VOID
)
{
    NTSTATUS status;
    ULONG bufferSize = 0;
    PSYSTEM_PROCESS_INFORMATION processInfo = NULL;
    PSYSTEM_PROCESS_INFORMATION currentProcess;
    
    // Get required buffer size
    status = ZwQuerySystemInformation(SystemProcessInformation, NULL, 0, &bufferSize);
    if (status != STATUS_INFO_LENGTH_MISMATCH) {
        return status;
    }
    
    // Allocate buffer
    processInfo = ExAllocatePool2(POOL_FLAG_NON_PAGED, bufferSize, NETQOS_TAG_GENERAL);
    if (processInfo == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Get process information
    status = ZwQuerySystemInformation(SystemProcessInformation, processInfo, bufferSize, &bufferSize);
    if (!NT_SUCCESS(status)) {
        ExFreePoolWithTag(processInfo, NETQOS_TAG_GENERAL);
        return status;
    }
    
    // Scan running processes
    currentProcess = processInfo;
    while (currentProcess != NULL) {
        if (currentProcess->ImageName.Buffer != NULL) {
            // Check against known signatures
            for (UINT32 i = 0; g_AntiCheatSignatures[i].DriverName != NULL; i++) {
                PANTICHEAT_SIGNATURE sig = &g_AntiCheatSignatures[i];
                
                if (sig->ProcessName != NULL) {
                    if (wcsstr(currentProcess->ImageName.Buffer, sig->ProcessName) != NULL) {
                        NetQoSDbgPrint("Anti-cheat process detected: %ws (%wZ)", 
                                       sig->DisplayName, &currentProcess->ImageName);
                        
                        // Log detection
                        NetQoSEtwLogAntiCheatDetected(sig->DisplayName, sig->RequiresCompatMode);
                        
                        if (sig->RequiresCompatMode && !g_AntiCheatState.CompatModeActive) {
                            wcscpy_s(g_AntiCheatState.DetectedAntiCheat, 
                                    sizeof(g_AntiCheatState.DetectedAntiCheat) / sizeof(WCHAR),
                                    sig->DisplayName);
                            NetQoSActivateCompatibilityMode(sig->DisplayName);
                        }
                        
                        g_AntiCheatState.AntiCheatDetections++;
                    }
                }
            }
        }
        
        g_AntiCheatState.ProcessesScanned++;
        
        // Move to next process
        if (currentProcess->NextEntryOffset == 0) {
            break;
        }
        currentProcess = (PSYSTEM_PROCESS_INFORMATION)((PUCHAR)currentProcess + currentProcess->NextEntryOffset);
    }
    
    ExFreePoolWithTag(processInfo, NETQOS_TAG_GENERAL);
    return STATUS_SUCCESS;
}

//
// Perform comprehensive anti-cheat scan
//
VOID
NetQoSPerformAntiCheatScan(
    VOID
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    
    if (!g_AntiCheatState.DetectionEnabled) {
        return;
    }
    
    KeQuerySystemTime(&currentTime);
    g_AntiCheatState.TotalScans++;
    
    // Check if it's time to scan drivers
    timeDiff.QuadPart = currentTime.QuadPart - g_AntiCheatState.LastDriverScan.QuadPart;
    if (timeDiff.QuadPart >= ANTICHEAT_DRIVER_SCAN_INTERVAL) {
        NetQoSScanAntiCheatDrivers();
        g_AntiCheatState.LastDriverScan = currentTime;
    }
    
    // Check if it's time to scan processes
    timeDiff.QuadPart = currentTime.QuadPart - g_AntiCheatState.LastProcessScan.QuadPart;
    if (timeDiff.QuadPart >= ANTICHEAT_PROCESS_SCAN_INTERVAL) {
        NetQoSScanAntiCheatProcesses();
        g_AntiCheatState.LastProcessScan = currentTime;
    }
}

//
// Activate compatibility mode
//
VOID
NetQoSActivateCompatibilityMode(
    _In_ PWSTR AntiCheatName
)
{
    extern NETQOS_DRIVER_CONTEXT g_DriverContext;
    
    if (g_AntiCheatState.CompatModeActive) {
        return; // Already active
    }
    
    NetQoSDbgPrint("Activating compatibility mode due to: %ws", AntiCheatName);
    
    // Set global compatibility mode
    g_DriverContext.CompatibilityMode = TRUE;
    g_AntiCheatState.CompatModeActive = TRUE;
    
    // Disable LWF fast path if enabled
    if (g_DriverContext.LwfEnabled) {
        // The LWF will automatically detect this and switch to pass-through mode
        NetQoSDbgPrint("LWF will switch to pass-through mode");
    }
    
    // Log the activation
    NetQoSEtwLogAntiCheatDetected(AntiCheatName, TRUE);
    
    // Mark for user notification
    g_AntiCheatState.UserNotified = FALSE;
    
    NetQoSDbgPrint("Compatibility mode activated - using WFP-only + DSCP tagging");
}

//
// Deactivate compatibility mode
//
VOID
NetQoSDeactivateCompatibilityMode(
    VOID
)
{
    extern NETQOS_DRIVER_CONTEXT g_DriverContext;
    
    if (!g_AntiCheatState.CompatModeActive) {
        return; // Already inactive
    }
    
    NetQoSDbgPrint("Deactivating compatibility mode");
    
    // Clear global compatibility mode
    g_DriverContext.CompatibilityMode = FALSE;
    g_AntiCheatState.CompatModeActive = FALSE;
    
    // Re-enable LWF fast path if available
    if (g_DriverContext.LwfEnabled) {
        NetQoSDbgPrint("LWF fast path re-enabled");
    }
    
    RtlZeroMemory(g_AntiCheatState.DetectedAntiCheat, sizeof(g_AntiCheatState.DetectedAntiCheat));
    
    NetQoSDbgPrint("Compatibility mode deactivated - full QoS features restored");
}

//
// Check if compatibility mode is active
//
BOOLEAN
NetQoSIsCompatibilityModeActive(
    VOID
)
{
    return g_AntiCheatState.CompatModeActive;
}

//
// Get anti-cheat detection status
//
VOID
NetQoSGetAntiCheatStatus(
    _Out_ PNETQOS_ANTICHEAT_STATUS Status
)
{
    Status->DetectionEnabled = g_AntiCheatState.DetectionEnabled;
    Status->CompatModeActive = g_AntiCheatState.CompatModeActive;
    Status->TotalScans = g_AntiCheatState.TotalScans;
    Status->DriversScanned = g_AntiCheatState.DriversScanned;
    Status->ProcessesScanned = g_AntiCheatState.ProcessesScanned;
    Status->AntiCheatDetections = g_AntiCheatState.AntiCheatDetections;
    Status->UserNotified = g_AntiCheatState.UserNotified;
    
    wcscpy_s(Status->DetectedAntiCheat, 
             sizeof(Status->DetectedAntiCheat) / sizeof(WCHAR),
             g_AntiCheatState.DetectedAntiCheat);
}

//
// Configure anti-cheat detection
//
NTSTATUS
NetQoSConfigureAntiCheatDetection(
    _In_ BOOLEAN EnableDetection,
    _In_ BOOLEAN ForceCompatMode
)
{
    g_AntiCheatState.DetectionEnabled = EnableDetection;
    
    if (ForceCompatMode && !g_AntiCheatState.CompatModeActive) {
        NetQoSActivateCompatibilityMode(L"Manual Override");
    } else if (!ForceCompatMode && g_AntiCheatState.CompatModeActive) {
        NetQoSDeactivateCompatibilityMode();
    }
    
    NetQoSDbgPrint("Anti-cheat detection configured: enabled=%d, force_compat=%d", 
                   EnableDetection, ForceCompatMode);
    
    return STATUS_SUCCESS;
}

//
// Periodic anti-cheat scan (called from worker thread)
//
VOID
NetQoSPeriodicAntiCheatScan(
    VOID
)
{
    static UINT32 scanCounter = 0;
    
    // Perform scan every few iterations to reduce overhead
    if ((++scanCounter % 10) == 0) {
        NetQoSPerformAntiCheatScan();
    }
}
