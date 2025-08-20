//
// NetQoS Driver - ETW (Event Tracing for Windows) Implementation
// High-performance push-based telemetry pipeline: driver → service → GUI
// No polling, cheap, debuggable, HLK-friendly
//

#include "netqos_common.h"
#include <evntrace.h>
#include <evntprov.h>

//
// ETW Provider GUID for NetQoS
// {2F94E5A4-8E5D-4D8A-9F4A-1B2C3D4E5F60}
//
DEFINE_GUID(NETQOS_ETW_PROVIDER_GUID,
    0x2F94E5A4, 0x8E5D, 0x4D8A, 0x9F, 0x4A, 0x1B, 0x2C, 0x3D, 0x4E, 0x5F, 0x60);

//
// ETW Event IDs
//
#define NETQOS_EVENT_FLOW_CREATED       1
#define NETQOS_EVENT_FLOW_DELETED       2
#define NETQOS_EVENT_PACKET_DROPPED     3
#define NETQOS_EVENT_CONGESTION_STATE   4
#define NETQOS_EVENT_BANDWIDTH_UPDATE   5
#define NETQOS_EVENT_PERFORMANCE_STATS  6
#define NETQOS_EVENT_OFFLOAD_STATE      7
#define NETQOS_EVENT_ANTICHEAT_DETECTED 8
#define NETQOS_EVENT_ERROR_CONDITION    9
#define NETQOS_EVENT_DEBUG_TRACE        10

//
// ETW Event Levels
//
#define NETQOS_ETW_LEVEL_ERROR          1
#define NETQOS_ETW_LEVEL_WARNING        2
#define NETQOS_ETW_LEVEL_INFO           3
#define NETQOS_ETW_LEVEL_VERBOSE        4
#define NETQOS_ETW_LEVEL_DEBUG          5

//
// ETW Keywords for filtering
//
#define NETQOS_ETW_KEYWORD_FLOWS        0x0000000000000001
#define NETQOS_ETW_KEYWORD_PERFORMANCE  0x0000000000000002
#define NETQOS_ETW_KEYWORD_DROPS        0x0000000000000004
#define NETQOS_ETW_KEYWORD_CONGESTION   0x0000000000000008
#define NETQOS_ETW_KEYWORD_OFFLOAD      0x0000000000000010
#define NETQOS_ETW_KEYWORD_ANTICHEAT    0x0000000000000020
#define NETQOS_ETW_KEYWORD_DEBUG        0x0000000000000040

//
// Global ETW registration handle
//
static REGHANDLE g_EtwRegHandle = 0;
static BOOLEAN g_EtwEnabled = FALSE;

//
// ETW event data structures
//
typedef struct _NETQOS_ETW_FLOW_EVENT {
    UINT64 FlowId;
    UINT32 SrcIP;
    UINT32 DstIP;
    UINT16 SrcPort;
    UINT16 DstPort;
    UINT8 Protocol;
    UINT8 Priority;
    UINT32 QueueLimit;
    UINT64 Timestamp;
} NETQOS_ETW_FLOW_EVENT, *PNETQOS_ETW_FLOW_EVENT;

typedef struct _NETQOS_ETW_DROP_EVENT {
    UINT64 FlowId;
    UINT32 PacketSize;
    UINT32 QueueDepth;
    UINT32 DropReason;
    UINT64 SojournTimeUs;
    UINT32 CobaltDropRate;
    UINT64 Timestamp;
} NETQOS_ETW_DROP_EVENT, *PNETQOS_ETW_DROP_EVENT;

typedef struct _NETQOS_ETW_CONGESTION_EVENT {
    UINT64 FlowId;
    UINT32 QueueDepth;
    UINT64 SojournTimeUs;
    UINT32 CobaltState;
    UINT32 BlueDropRate;
    BOOLEAN EcnMarked;
    UINT64 Timestamp;
} NETQOS_ETW_CONGESTION_EVENT, *PNETQOS_ETW_CONGESTION_EVENT;

typedef struct _NETQOS_ETW_BANDWIDTH_EVENT {
    UINT64 IngressBandwidth;
    UINT64 EgressBandwidth;
    UINT64 IngressUtilization;
    UINT64 EgressUtilization;
    UINT32 ActiveFlows;
    UINT64 Timestamp;
} NETQOS_ETW_BANDWIDTH_EVENT, *PNETQOS_ETW_BANDWIDTH_EVENT;

typedef struct _NETQOS_ETW_PERFORMANCE_EVENT {
    UINT32 CpuNumber;
    UINT64 PacketsProcessed;
    UINT64 PacketsDropped;
    UINT64 FastPathHits;
    UINT64 SlowPathHits;
    UINT64 AvgProcessingTimeUs;
    UINT32 ActiveFlows;
    UINT64 Timestamp;
} NETQOS_ETW_PERFORMANCE_EVENT, *PNETQOS_ETW_PERFORMANCE_EVENT;

typedef struct _NETQOS_ETW_OFFLOAD_EVENT {
    UINT64 FlowId;
    BOOLEAN IsElephantFlow;
    BOOLEAN TsoEnabled;
    BOOLEAN RscEnabled;
    UINT64 VirtualSegments;
    UINT64 BytesWithOffload;
    UINT64 BytesWithoutOffload;
    UINT64 Timestamp;
} NETQOS_ETW_OFFLOAD_EVENT, *PNETQOS_ETW_OFFLOAD_EVENT;

//
// Drop reason codes
//
typedef enum _NETQOS_DROP_REASON {
    NETQOS_DROP_QUEUE_FULL = 1,
    NETQOS_DROP_COBALT_CODEL = 2,
    NETQOS_DROP_COBALT_BLUE = 3,
    NETQOS_DROP_BANDWIDTH_LIMIT = 4,
    NETQOS_DROP_MEMORY_ALLOCATION = 5,
    NETQOS_DROP_OFFLOAD_FAIRNESS = 6
} NETQOS_DROP_REASON;

//
// Initialize ETW provider
//
NTSTATUS
NetQoSInitializeEtw(
    VOID
)
{
    NTSTATUS status;
    
    NetQoSDbgPrint("Initializing ETW provider");
    
    // Register ETW provider
    status = EventRegister(
        &NETQOS_ETW_PROVIDER_GUID,
        NULL,                           // Enable callback
        NULL,                           // Enable callback context
        &g_EtwRegHandle);
    
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("EventRegister failed: 0x%08X", status);
        g_EtwRegHandle = 0;
        g_EtwEnabled = FALSE;
        return status;
    }
    
    g_EtwEnabled = TRUE;
    NetQoSDbgPrint("ETW provider registered successfully (handle: %p)", g_EtwRegHandle);
    
    return STATUS_SUCCESS;
}

//
// Cleanup ETW provider
//
VOID
NetQoSCleanupEtw(
    VOID
)
{
    if (g_EtwRegHandle != 0) {
        EventUnregister(g_EtwRegHandle);
        g_EtwRegHandle = 0;
        g_EtwEnabled = FALSE;
        NetQoSDbgPrint("ETW provider unregistered");
    }
}

//
// Check if ETW is enabled and event should be logged
//
FORCEINLINE
BOOLEAN
NetQoSEtwShouldLog(
    _In_ UCHAR Level,
    _In_ ULONGLONG Keyword
)
{
    return g_EtwEnabled && 
           EventEnabledEx(g_EtwRegHandle, Level, Keyword, 0);
}

//
// Generate unique flow ID for ETW events
//
FORCEINLINE
UINT64
NetQoSGenerateFlowId(
    _In_ PNETQOS_FLOW Flow
)
{
    // Use flow memory address as unique ID (simple but effective)
    return (UINT64)(ULONG_PTR)Flow;
}

//
// Log flow creation event
//
VOID
NetQoSEtwLogFlowCreated(
    _In_ PNETQOS_FLOW Flow
)
{
    NETQOS_ETW_FLOW_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_INFO, NETQOS_ETW_KEYWORD_FLOWS)) {
        return;
    }
    
    // Fill event data
    event.FlowId = NetQoSGenerateFlowId(Flow);
    
    if (Flow->Key.IpVersion == 4) {
        event.SrcIP = Flow->Key.Address.IPv4.SrcIPv4;
        event.DstIP = Flow->Key.Address.IPv4.DstIPv4;
    } else {
        // For IPv6, use hash of addresses
        event.SrcIP = NetQoSHashHost(Flow->Key.Address.IPv6.SrcIPv6, 16);
        event.DstIP = NetQoSHashHost(Flow->Key.Address.IPv6.DstIPv6, 16);
    }
    
    event.SrcPort = Flow->Key.SrcPort;
    event.DstPort = Flow->Key.DstPort;
    event.Protocol = Flow->Key.Protocol;
    event.Priority = Flow->Priority;
    event.QueueLimit = Flow->QueueLimit;
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptor
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_FLOW_CREATED,
                 NETQOS_ETW_LEVEL_INFO,
                 NETQOS_ETW_KEYWORD_FLOWS,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}

//
// Log flow deletion event
//
VOID
NetQoSEtwLogFlowDeleted(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNETQOS_FLOW_STATS FinalStats
)
{
    NETQOS_ETW_FLOW_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[2];
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_INFO, NETQOS_ETW_KEYWORD_FLOWS)) {
        return;
    }
    
    // Fill basic flow info
    event.FlowId = NetQoSGenerateFlowId(Flow);
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptors
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    EventDataDescCreate(&dataDescriptor[1], FinalStats, sizeof(NETQOS_FLOW_STATS));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_FLOW_DELETED,
                 NETQOS_ETW_LEVEL_INFO,
                 NETQOS_ETW_KEYWORD_FLOWS,
                 0,
                 NULL,
                 NULL,
                 2,
                 dataDescriptor);
}

//
// Log packet drop event
//
VOID
NetQoSEtwLogPacketDropped(
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 PacketSize,
    _In_ NETQOS_DROP_REASON DropReason,
    _In_ LARGE_INTEGER SojournTime
)
{
    NETQOS_ETW_DROP_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    UINT32 cobaltDropRate = 0;
    UINT32 codelCount = 0;
    BOOLEAN blueActive = FALSE;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_WARNING, NETQOS_ETW_KEYWORD_DROPS)) {
        return;
    }
    
    // Get COBALT state
    NetQoSGetCobaltStats(Flow, &cobaltDropRate, &codelCount, &blueActive);
    
    // Fill event data
    event.FlowId = NetQoSGenerateFlowId(Flow);
    event.PacketSize = PacketSize;
    event.QueueDepth = Flow->QueueLength;
    event.DropReason = (UINT32)DropReason;
    event.SojournTimeUs = SojournTime.QuadPart / 10; // Convert to microseconds
    event.CobaltDropRate = cobaltDropRate;
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptor
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_PACKET_DROPPED,
                 NETQOS_ETW_LEVEL_WARNING,
                 NETQOS_ETW_KEYWORD_DROPS,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}

//
// Log congestion state change
//
VOID
NetQoSEtwLogCongestionState(
    _In_ PNETQOS_FLOW Flow,
    _In_ LARGE_INTEGER SojournTime,
    _In_ BOOLEAN EcnMarked
)
{
    NETQOS_ETW_CONGESTION_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    UINT32 cobaltDropRate = 0;
    UINT32 codelCount = 0;
    BOOLEAN blueActive = FALSE;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_VERBOSE, NETQOS_ETW_KEYWORD_CONGESTION)) {
        return;
    }
    
    // Get COBALT state
    NetQoSGetCobaltStats(Flow, &cobaltDropRate, &codelCount, &blueActive);
    
    // Fill event data
    event.FlowId = NetQoSGenerateFlowId(Flow);
    event.QueueDepth = Flow->QueueLength;
    event.SojournTimeUs = SojournTime.QuadPart / 10;
    event.CobaltState = codelCount | (blueActive ? 0x80000000 : 0);
    event.BlueDropRate = cobaltDropRate;
    event.EcnMarked = EcnMarked;
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptor
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_CONGESTION_STATE,
                 NETQOS_ETW_LEVEL_VERBOSE,
                 NETQOS_ETW_KEYWORD_CONGESTION,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}

//
// Log bandwidth utilization update
//
VOID
NetQoSEtwLogBandwidthUpdate(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NETQOS_ETW_BANDWIDTH_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    UINT64 ingressTokens, egressTokens, dummyCapacity, dummyRate;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_VERBOSE, NETQOS_ETW_KEYWORD_PERFORMANCE)) {
        return;
    }
    
    // Get current bandwidth state
    NetQoSGetTokenBucketStatus(&DriverContext->IngressBucket, &ingressTokens, &dummyCapacity, &dummyRate);
    NetQoSGetTokenBucketStatus(&DriverContext->EgressBucket, &egressTokens, &dummyCapacity, &dummyRate);
    
    // Fill event data
    event.IngressBandwidth = DriverContext->Config.IngressBandwidth;
    event.EgressBandwidth = DriverContext->Config.EgressBandwidth;
    event.IngressUtilization = ((dummyCapacity - ingressTokens) * 100) / dummyCapacity;
    event.EgressUtilization = ((dummyCapacity - egressTokens) * 100) / dummyCapacity;
    event.ActiveFlows = DriverContext->GlobalStats.ActiveFlows;
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptor
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_BANDWIDTH_UPDATE,
                 NETQOS_ETW_LEVEL_VERBOSE,
                 NETQOS_ETW_KEYWORD_PERFORMANCE,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}

//
// Log per-CPU performance statistics
//
VOID
NetQoSEtwLogPerformanceStats(
    _In_ UINT32 CpuNumber,
    _In_ PNETQOS_PERCPU_STATS Stats
)
{
    NETQOS_ETW_PERFORMANCE_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_VERBOSE, NETQOS_ETW_KEYWORD_PERFORMANCE)) {
        return;
    }
    
    // Fill event data
    event.CpuNumber = CpuNumber;
    event.PacketsProcessed = Stats->PacketsProcessed;
    event.PacketsDropped = Stats->PacketsDropped;
    event.FastPathHits = Stats->FastPathHits;
    event.SlowPathHits = Stats->SlowPathHits;
    event.AvgProcessingTimeUs = Stats->AvgProcessingTimeUs;
    event.ActiveFlows = Stats->ActiveFlows;
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptor
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_PERFORMANCE_STATS,
                 NETQOS_ETW_LEVEL_VERBOSE,
                 NETQOS_ETW_KEYWORD_PERFORMANCE,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}

//
// Log offload state change
//
VOID
NetQoSEtwLogOffloadState(
    _In_ PNETQOS_FLOW Flow
)
{
    NETQOS_ETW_OFFLOAD_EVENT event;
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    NETQOS_OFFLOAD_STATS offloadStats;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_INFO, NETQOS_ETW_KEYWORD_OFFLOAD)) {
        return;
    }
    
    // Get offload statistics
    NetQoSGetOffloadStats(Flow, &offloadStats);
    
    // Fill event data
    event.FlowId = NetQoSGenerateFlowId(Flow);
    event.IsElephantFlow = offloadStats.IsElephantFlow;
    event.TsoEnabled = offloadStats.TsoEnabled;
    event.RscEnabled = offloadStats.RscEnabled;
    event.VirtualSegments = offloadStats.TotalVirtualSegments;
    event.BytesWithOffload = offloadStats.BytesSentWithOffload;
    event.BytesWithoutOffload = offloadStats.BytesSentWithoutOffload;
    KeQuerySystemTime((PLARGE_INTEGER)&event.Timestamp);
    
    // Setup data descriptor
    EventDataDescCreate(&dataDescriptor[0], &event, sizeof(event));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_OFFLOAD_STATE,
                 NETQOS_ETW_LEVEL_INFO,
                 NETQOS_ETW_KEYWORD_OFFLOAD,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}

//
// Log anti-cheat detection
//
VOID
NetQoSEtwLogAntiCheatDetected(
    _In_ PWSTR AntiCheatName,
    _In_ BOOLEAN CompatibilityModeEnabled
)
{
    EVENT_DATA_DESCRIPTOR dataDescriptor[2];
    LARGE_INTEGER timestamp;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_WARNING, NETQOS_ETW_KEYWORD_ANTICHEAT)) {
        return;
    }
    
    KeQuerySystemTime(&timestamp);
    
    // Setup data descriptors
    EventDataDescCreate(&dataDescriptor[0], &timestamp, sizeof(timestamp));
    EventDataDescCreate(&dataDescriptor[1], AntiCheatName, 
                       (ULONG)((wcslen(AntiCheatName) + 1) * sizeof(WCHAR)));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_ANTICHEAT_DETECTED,
                 NETQOS_ETW_LEVEL_WARNING,
                 NETQOS_ETW_KEYWORD_ANTICHEAT,
                 0,
                 NULL,
                 NULL,
                 2,
                 dataDescriptor);
    
    NetQoSDbgPrint("ETW: Anti-cheat detected: %ws (compat mode: %d)", 
                   AntiCheatName, CompatibilityModeEnabled);
}

//
// Log error condition
//
VOID
NetQoSEtwLogError(
    _In_ NTSTATUS ErrorCode,
    _In_ PWSTR ErrorDescription
)
{
    EVENT_DATA_DESCRIPTOR dataDescriptor[3];
    LARGE_INTEGER timestamp;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_ERROR, 0xFFFFFFFFFFFFFFFF)) {
        return;
    }
    
    KeQuerySystemTime(&timestamp);
    
    // Setup data descriptors
    EventDataDescCreate(&dataDescriptor[0], &timestamp, sizeof(timestamp));
    EventDataDescCreate(&dataDescriptor[1], &ErrorCode, sizeof(ErrorCode));
    EventDataDescCreate(&dataDescriptor[2], ErrorDescription,
                       (ULONG)((wcslen(ErrorDescription) + 1) * sizeof(WCHAR)));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_ERROR_CONDITION,
                 NETQOS_ETW_LEVEL_ERROR,
                 0xFFFFFFFFFFFFFFFF,
                 0,
                 NULL,
                 NULL,
                 3,
                 dataDescriptor);
}

//
// Periodic ETW statistics reporting (called from worker thread)
//
VOID
NetQoSEtwReportPeriodicStats(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    static LARGE_INTEGER lastReport = {0};
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    
    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - lastReport.QuadPart;
    
    // Report every 5 seconds
    if (timeDiff.QuadPart < 50000000LL) { // 5 seconds in 100ns units
        return;
    }
    
    // Report bandwidth utilization
    NetQoSEtwLogBandwidthUpdate(DriverContext);
    
    // Report per-CPU performance stats
    for (UINT32 cpu = 0; cpu < DriverContext->ProcessorCount; cpu++) {
        NETQOS_PERCPU_STATS stats;
        NetQoSGetPerCpuStats(DriverContext, cpu, &stats);
        NetQoSEtwLogPerformanceStats(cpu, &stats);
    }
    
    lastReport = currentTime;
}

//
// Log L4S probe result
//
VOID
NetQoSEtwLogL4sProbeResult(
    _In_ PNETQOS_L4S_PROBE_STATE ProbeState
)
{
    EVENT_DATA_DESCRIPTOR dataDescriptor[1];
    LARGE_INTEGER timestamp;
    
    if (!NetQoSEtwShouldLog(NETQOS_ETW_LEVEL_INFO, NETQOS_ETW_KEYWORD_FLOWS)) {
        return;
    }
    
    KeQuerySystemTime(&timestamp);
    
    // Setup data descriptor with probe state
    EventDataDescCreate(&dataDescriptor[0], ProbeState, sizeof(NETQOS_L4S_PROBE_STATE));
    
    // Write event
    EventWriteEx(g_EtwRegHandle,
                 NETQOS_EVENT_DEBUG_TRACE, // Reuse debug trace event ID
                 NETQOS_ETW_LEVEL_INFO,
                 NETQOS_ETW_KEYWORD_FLOWS,
                 0,
                 NULL,
                 NULL,
                 1,
                 dataDescriptor);
}
