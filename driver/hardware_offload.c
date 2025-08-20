#include "netqos_common.h"
#include <ndis.h>
#include <ntddndis.h>

// Hardware offload and DCB ETS implementation
// Provides hardware acceleration for QoS operations with automatic fallback

// Global hardware capabilities cache
static NETQOS_HARDWARE_QOS_CAPABILITIES g_GlobalHardwareCapabilities = {0};
static BOOLEAN g_HardwareCapabilitiesProbed = FALSE;

// Hardware OID definitions for DCB and QoS
#define OID_QOS_CAPABILITIES 0x00010201
#define OID_QOS_PARAMETERS  0x00010202
#define OID_DCB_CAPABILITIES 0x00010203
#define OID_DCB_PARAMETERS  0x00010204

// DCB ETS configuration structure
typedef struct _NDIS_DCB_ETS_CONFIG {
    UINT32 PriorityGroup;
    UINT32 PriorityGroupMap;
    UINT32 TcBandwidthAssignment[8];
    UINT32 TcTsaAssignment[8];
    UINT32 TcTsaMap;
} NDIS_DCB_ETS_CONFIG, *PNDIS_DCB_ETS_CONFIG;

// DCB PFC configuration structure
typedef struct _NDIS_DCB_PFC_CONFIG {
    UINT32 PriorityEnableBitmap;
    UINT32 PriorityPauseBitmap;
} NDIS_DCB_PFC_CONFIG, *PNDIS_DCB_PFC_CONFIG;

// Hardware queue mapping table
typedef struct _NETQOS_HARDWARE_QUEUE_MAP {
    UINT32 FlowHash;
    UINT32 TrafficClass;
    UINT32 QueueIndex;
    UINT64 LastUsed;
    BOOLEAN IsActive;
} NETQOS_HARDWARE_QUEUE_MAP, *PNETQOS_HARDWARE_QUEUE_MAP;

// Per-interface hardware context
typedef struct _NETQOS_HARDWARE_INTERFACE_CONTEXT {
    NET_IFINDEX InterfaceIndex;
    BOOLEAN HardwareQosSupported;
    BOOLEAN HardwareQosEnabled;
    NETQOS_HARDWARE_QOS_CAPABILITIES Capabilities;
    NETQOS_HARDWARE_QOS_CONFIG Config;
    NETQOS_HARDWARE_QOS_STATS Stats;
    NETQOS_HARDWARE_QUEUE_MAP QueueMap[NETQOS_MAX_FLOWS];
    UINT32 QueueMapCount;
    KSPIN_LOCK QueueMapLock;
    NDIS_HANDLE NdisBindingHandle;
    BOOLEAN FallbackToSoftware;
    LARGE_INTEGER LastFallbackCheck;
} NETQOS_HARDWARE_INTERFACE_CONTEXT, *PNETQOS_HARDWARE_INTERFACE_CONTEXT;

// Global interface context table
static NETQOS_HARDWARE_INTERFACE_CONTEXT* g_InterfaceContexts[NETQOS_MAX_INTERFACES] = {0};
static UINT32 g_InterfaceCount = 0;
static KSPIN_LOCK g_InterfaceTableLock;

// Forward declarations
static NTSTATUS NetQoSProbeInterfaceHardwareCapabilities(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities);
static NTSTATUS NetQoSConfigureInterfaceDcbEts(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CONFIG Config);
static NTSTATUS NetQoSConfigureInterfaceDcbPfc(PNET_IFINDEX InterfaceIndex, PNETQOS_HARDWARE_QOS_CONFIG Config);
static NTSTATUS NetQoSMapFlowToHardwareQueueInternal(PNET_IFINDEX InterfaceIndex, PNETQOS_FLOW Flow, PUINT32 TrafficClass, PUINT32 QueueIndex);
static BOOLEAN NetQoSValidateHardwareConfigInternal(PNETQOS_HARDWARE_QOS_CONFIG Config);
static VOID NetQoSHardwareFallbackWorker(PVOID Context);

/**
 * Initialize hardware QoS system
 */
NTSTATUS
NetQoSInitializeHardwareQos(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NTSTATUS status;
    
    NetQoSDbgPrint("Initializing hardware QoS system");
    
    // Initialize global interface table
    KeInitializeSpinLock(&g_InterfaceTableLock);
    RtlZeroMemory(g_InterfaceContexts, sizeof(g_InterfaceContexts));
    g_InterfaceCount = 0;
    
    // Initialize driver context hardware fields
    DriverContext->HardwareQosEnabled = FALSE;
    DriverContext->HardwareQosSupported = FALSE;
    RtlZeroMemory(&DriverContext->HardwareCapabilities, sizeof(DriverContext->HardwareCapabilities));
    RtlZeroMemory(&DriverContext->HardwareConfig, sizeof(DriverContext->HardwareConfig));
    RtlZeroMemory(&DriverContext->HardwareStats, sizeof(DriverContext->HardwareStats));
    
    // Probe global hardware capabilities
    status = NetQoSProbeGlobalHardwareCapabilities(&g_GlobalHardwareCapabilities);
    if (NT_SUCCESS(status)) {
        g_HardwareCapabilitiesProbed = TRUE;
        DriverContext->HardwareQosSupported = TRUE;
        NetQoSDbgPrint("Hardware QoS capabilities detected globally");
    } else {
        NetQoSDbgPrint("No global hardware QoS capabilities detected: 0x%08X", status);
    }
    
    NetQoSDbgPrint("Hardware QoS system initialized");
    return STATUS_SUCCESS;
}

/**
 * Cleanup hardware QoS system
 */
VOID
NetQoSCleanupHardwareQos(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NetQoSDbgPrint("Cleaning up hardware QoS system");
    
    // Disable hardware acceleration on all interfaces
    for (UINT32 i = 0; i < g_InterfaceCount; i++) {
        if (g_InterfaceContexts[i] != NULL) {
            NetQoSDisableHardwareAcceleration(g_InterfaceContexts[i]->InterfaceIndex);
        }
    }
    
    // Free interface contexts
    KeAcquireSpinLock(&g_InterfaceTableLock, &g_OldIrql);
    for (UINT32 i = 0; i < g_InterfaceCount; i++) {
        if (g_InterfaceContexts[i] != NULL) {
            ExFreePoolWithTag(g_InterfaceContexts[i], NETQOS_POOL_TAG);
            g_InterfaceContexts[i] = NULL;
        }
    }
    g_InterfaceCount = 0;
    KeReleaseSpinLock(&g_InterfaceTableLock, g_OldIrql);
    
    // Reset driver context
    DriverContext->HardwareQosEnabled = FALSE;
    DriverContext->HardwareQosSupported = FALSE;
    
    NetQoSDbgPrint("Hardware QoS system cleaned up");
}

/**
 * Probe hardware capabilities for a specific interface
 */
NTSTATUS
NetQoSProbeHardwareCapabilities(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities
)
{
    NTSTATUS status;
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    
    if (Capabilities == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Check if we already have a context for this interface
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext != NULL) {
        // Return cached capabilities
        RtlCopyMemory(Capabilities, &interfaceContext->Capabilities, sizeof(*Capabilities));
        return STATUS_SUCCESS;
    }
    
    // Probe interface-specific capabilities
    status = NetQoSProbeInterfaceHardwareCapabilities(InterfaceIndex, Capabilities);
    if (NT_SUCCESS(status)) {
        // Create and cache interface context
        status = NetQoSCreateInterfaceContext(InterfaceIndex, Capabilities);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to create interface context: 0x%08X", status);
        }
    }
    
    return status;
}

/**
 * Configure hardware QoS for an interface
 */
NTSTATUS
NetQoSConfigureHardwareQos(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    NTSTATUS status;
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    
    if (Config == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Validate configuration
    if (!NetQoSValidateHardwareConfigInternal(Config)) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Find or create interface context
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext == NULL) {
        // Create context with default capabilities
        NETQOS_HARDWARE_QOS_CAPABILITIES capabilities = {0};
        status = NetQoSProbeHardwareCapabilities(InterfaceIndex, &capabilities);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        
        status = NetQoSCreateInterfaceContext(InterfaceIndex, &capabilities);
        if (!NT_SUCCESS(status)) {
            return status;
        }
        
        interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
        if (interfaceContext == NULL) {
            return STATUS_UNSUCCESSFUL;
        }
    }
    
    // Check if hardware supports the requested configuration
    if (!NetQoSHardwareSupportsConfig(&interfaceContext->Capabilities, Config)) {
        NetQoSDbgPrint("Hardware does not support requested QoS configuration");
        return STATUS_NOT_SUPPORTED;
    }
    
    // Configure DCB ETS if enabled
    if (Config->DcbEtsEnabled) {
        status = NetQoSConfigureInterfaceDcbEts(InterfaceIndex, Config);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("DCB ETS configuration failed: 0x%08X", status);
            return status;
        }
    }
    
    // Configure DCB PFC if enabled
    if (Config->DcbPfcEnabled) {
        status = NetQoSConfigureInterfaceDcbPfc(InterfaceIndex, Config);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("DCB PFC configuration failed: 0x%08X", status);
            return status;
        }
    }
    
    // Update interface context
    KeAcquireSpinLock(&interfaceContext->QueueMapLock, &g_OldIrql);
    RtlCopyMemory(&interfaceContext->Config, Config, sizeof(*Config));
    interfaceContext->HardwareQosEnabled = Config->HardwareAccelerationEnabled;
    KeReleaseSpinLock(&interfaceContext->QueueMapLock, g_OldIrql);
    
    NetQoSDbgPrint("Hardware QoS configured successfully for interface %u", InterfaceIndex);
    return STATUS_SUCCESS;
}

/**
 * Enable/disable hardware acceleration for an interface
 */
NTSTATUS
NetQoSEnableHardwareAcceleration(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ BOOLEAN Enable
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    if (Enable && !interfaceContext->HardwareQosSupported) {
        return STATUS_NOT_SUPPORTED;
    }
    
    KeAcquireSpinLock(&interfaceContext->QueueMapLock, &g_OldIrql);
    interfaceContext->HardwareQosEnabled = Enable;
    interfaceContext->Config.HardwareAccelerationEnabled = Enable;
    KeReleaseSpinLock(&interfaceContext->QueueMapLock, g_OldIrql);
    
    if (Enable) {
        NetQoSDbgPrint("Hardware acceleration enabled for interface %u", InterfaceIndex);
    } else {
        NetQoSDbgPrint("Hardware acceleration disabled for interface %u", InterfaceIndex);
    }
    
    return STATUS_SUCCESS;
}

/**
 * Map a flow to hardware queue
 */
NTSTATUS
NetQoSMapFlowToHardwareQueue(
    _In_ PNETQOS_FLOW Flow,
    _Out_ PUINT32 TrafficClass,
    _Out_ PUINT32 QueueIndex
)
{
    if (Flow == NULL || TrafficClass == NULL || QueueIndex == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Use flow's assigned CPU to determine interface
    NET_IFINDEX interfaceIndex = NetQoSGetFlowInterfaceIndex(Flow);
    if (interfaceIndex == 0) {
        return STATUS_NOT_FOUND;
    }
    
    return NetQoSMapFlowToHardwareQueueInternal(interfaceIndex, Flow, TrafficClass, QueueIndex);
}

/**
 * Get hardware QoS statistics for an interface
 */
NTSTATUS
NetQoSGetHardwareQosStats(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNETQOS_HARDWARE_QOS_STATS Stats
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    
    if (Stats == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    // Copy current statistics
    RtlCopyMemory(Stats, &interfaceContext->Stats, sizeof(*Stats));
    
    return STATUS_SUCCESS;
}

/**
 * Validate hardware QoS configuration
 */
NTSTATUS
NetQoSValidateHardwareConfig(
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    if (Config == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!NetQoSValidateHardwareConfigInternal(Config)) {
        return STATUS_INVALID_PARAMETER;
    }
    
    return STATUS_SUCCESS;
}

/**
 * Fallback to software QoS for an interface
 */
NTSTATUS
NetQoSFallbackToSoftwareQos(
    _In_ NET_IFINDEX InterfaceIndex
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    NetQoSDbgPrint("Falling back to software QoS for interface %u", InterfaceIndex);
    
    // Disable hardware acceleration
    KeAcquireSpinLock(&interfaceContext->QueueMapLock, &g_OldIrql);
    interfaceContext->HardwareQosEnabled = FALSE;
    interfaceContext->Config.HardwareAccelerationEnabled = FALSE;
    interfaceContext->FallbackToSoftware = TRUE;
    interfaceContext->LastFallbackCheck = KeQuerySystemTime();
    KeReleaseSpinLock(&interfaceContext->QueueMapLock, g_OldIrql);
    
    // Update statistics
    interfaceContext->Stats.FallbackToSoftware = TRUE;
    interfaceContext->Stats.HardwareAccelerationActive = FALSE;
    
    return STATUS_SUCCESS;
}

/**
 * Check if hardware acceleration is supported for an interface
 */
BOOLEAN
NetQoSIsHardwareAccelerationSupported(
    _In_ NET_IFINDEX InterfaceIndex
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext == NULL) {
        return FALSE;
    }
    
    return interfaceContext->HardwareQosSupported;
}

/**
 * Configure DCB ETS for an interface
 */
NTSTATUS
NetQoSConfigureDcbEts(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    return NetQoSConfigureInterfaceDcbEts(InterfaceIndex, Config);
}

/**
 * Configure DCB PFC for an interface
 */
NTSTATUS
NetQoSConfigureDcbPfc(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    return NetQoSConfigureInterfaceDcbPfc(InterfaceIndex, Config);
}

// Internal helper functions

/**
 * Probe interface-specific hardware capabilities
 */
static NTSTATUS
NetQoSProbeInterfaceHardwareCapabilities(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities
)
{
    NTSTATUS status;
    NDIS_STATUS ndisStatus;
    NDIS_OID oid;
    NDIS_DEVICE_OBJECT_ATTRIBUTES deviceAttributes;
    NDIS_HANDLE ndisHandle;
    
    NetQoSDbgPrint("Probing hardware capabilities for interface %u", InterfaceIndex);
    
    // Initialize capabilities structure
    RtlZeroMemory(Capabilities, sizeof(*Capabilities));
    
    // Try to open NDIS binding for this interface
    status = NetQoSOpenNdisBinding(InterfaceIndex, &ndisHandle);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to open NDIS binding: 0x%08X", status);
        return status;
    }
    
    // Probe DCB capabilities
    oid = OID_DCB_CAPABILITIES;
    status = NetQoSQueryNdisOid(ndisHandle, oid, NULL, 0, NULL, 0);
    if (NT_SUCCESS(status)) {
        Capabilities->DcbEtsSupported = TRUE;
        Capabilities->DcbPfcSupported = TRUE;
        NetQoSDbgPrint("DCB capabilities detected");
    }
    
    // Probe QoS capabilities
    oid = OID_QOS_CAPABILITIES;
    status = NetQoSQueryNdisOid(ndisHandle, oid, NULL, 0, NULL, 0);
    if (NT_SUCCESS(status)) {
        Capabilities->QosHardwareQueuesSupported = TRUE;
        Capabilities->QosPriorityMappingSupported = TRUE;
        NetQoSDbgPrint("QoS capabilities detected");
    }
    
    // Set reasonable defaults for supported features
    if (Capabilities->DcbEtsSupported || Capabilities->QosHardwareQueuesSupported) {
        Capabilities->MaxTrafficClasses = 8;
        Capabilities->MaxQueuesPerClass = 16;
        Capabilities->SupportedBandwidthGranularity = 1000000; // 1 Mbps
        Capabilities->HardwareTimestampingSupported = TRUE;
        Capabilities->HardwareEcnMarkingSupported = TRUE;
    }
    
    // Close NDIS binding
    NetQoSCloseNdisBinding(ndisHandle);
    
    NetQoSDbgPrint("Hardware capabilities probe completed for interface %u", InterfaceIndex);
    return STATUS_SUCCESS;
}

/**
 * Configure DCB ETS on an interface
 */
static NTSTATUS
NetQoSConfigureInterfaceDcbEts(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    NTSTATUS status;
    NDIS_STATUS ndisStatus;
    NDIS_DCB_ETS_CONFIG etsConfig;
    NDIS_HANDLE ndisHandle;
    
    NetQoSDbgPrint("Configuring DCB ETS for interface %u", InterfaceIndex);
    
    // Open NDIS binding
    status = NetQoSOpenNdisBinding(InterfaceIndex, &ndisHandle);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    
    // Prepare ETS configuration
    RtlZeroMemory(&etsConfig, sizeof(etsConfig));
    etsConfig.PriorityGroup = 0;
    etsConfig.PriorityGroupMap = 0x00; // All priorities in group 0
    
    // Configure traffic class bandwidth allocation
    for (UINT32 i = 0; i < Config->TrafficClassCount && i < 8; i++) {
        etsConfig.TcBandwidthAssignment[i] = (UINT32)(Config->BandwidthAllocation[i] / 1000000); // Convert to Mbps
        etsConfig.TcTsaAssignment[i] = 0; // Strict priority
    }
    
    // Set TSA map (all traffic classes use strict priority)
    etsConfig.TcTsaMap = 0x00;
    
    // Send configuration to hardware
    status = NetQoSSetNdisOid(ndisHandle, OID_DCB_PARAMETERS, &etsConfig, sizeof(etsConfig));
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("DCB ETS configuration failed: 0x%08X", status);
    } else {
        NetQoSDbgPrint("DCB ETS configured successfully");
    }
    
    // Close NDIS binding
    NetQoSCloseNdisBinding(ndisHandle);
    
    return status;
}

/**
 * Configure DCB PFC on an interface
 */
static NTSTATUS
NetQoSConfigureInterfaceDcbPfc(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    NTSTATUS status;
    NDIS_STATUS ndisStatus;
    NDIS_DCB_PFC_CONFIG pfcConfig;
    NDIS_HANDLE ndisHandle;
    
    NetQoSDbgPrint("Configuring DCB PFC for interface %u", InterfaceIndex);
    
    // Open NDIS binding
    status = NetQoSOpenNdisBinding(InterfaceIndex, &ndisHandle);
    if (!NT_SUCCESS(status)) {
        return status;
    }
    
    // Prepare PFC configuration
    RtlZeroMemory(&pfcConfig, sizeof(pfcConfig));
    
    // Enable PFC for all traffic classes
    pfcConfig.PriorityEnableBitmap = 0xFF;
    pfcConfig.PriorityPauseBitmap = 0x00; // No pause frames initially
    
    // Send configuration to hardware
    status = NetQoSSetNdisOid(ndisHandle, OID_DCB_PARAMETERS, &pfcConfig, sizeof(pfcConfig));
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("DCB PFC configuration failed: 0x%08X", status);
    } else {
        NetQoSDbgPrint("DCB PFC configured successfully");
    }
    
    // Close NDIS binding
    NetQoSCloseNdisBinding(ndisHandle);
    
    return status;
}

/**
 * Map flow to hardware queue (internal implementation)
 */
static NTSTATUS
NetQoSMapFlowToHardwareQueueInternal(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_FLOW Flow,
    _Out_ PUINT32 TrafficClass,
    _Out_ PUINT32 QueueIndex
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext;
    UINT32 flowHash;
    UINT32 trafficClass;
    UINT32 queueIndex;
    
    interfaceContext = NetQoSFindInterfaceContext(InterfaceIndex);
    if (interfaceContext == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    if (!interfaceContext->HardwareQosEnabled) {
        return STATUS_NOT_SUPPORTED;
    }
    
    // Calculate flow hash for consistent mapping
    flowHash = NetQoSCalculateFlowHash(Flow);
    
    // Map to traffic class based on flow priority
    trafficClass = Flow->Priority % interfaceContext->Capabilities.MaxTrafficClasses;
    
    // Map to queue within traffic class based on flow hash
    queueIndex = flowHash % interfaceContext->Capabilities.MaxQueuesPerClass;
    
    // Update queue mapping table
    KeAcquireSpinLock(&interfaceContext->QueueMapLock, &g_OldIrql);
    
    // Find existing mapping or create new one
    BOOLEAN mappingFound = FALSE;
    for (UINT32 i = 0; i < interfaceContext->QueueMapCount; i++) {
        if (interfaceContext->QueueMap[i].FlowHash == flowHash) {
            interfaceContext->QueueMap[i].TrafficClass = trafficClass;
            interfaceContext->QueueMap[i].QueueIndex = queueIndex;
            interfaceContext->QueueMap[i].LastUsed = KeQuerySystemTime().QuadPart;
            mappingFound = TRUE;
            break;
        }
    }
    
    if (!mappingFound && interfaceContext->QueueMapCount < NETQOS_MAX_FLOWS) {
        UINT32 index = interfaceContext->QueueMapCount++;
        interfaceContext->QueueMap[index].FlowHash = flowHash;
        interfaceContext->QueueMap[index].TrafficClass = trafficClass;
        interfaceContext->QueueMap[index].QueueIndex = queueIndex;
        interfaceContext->QueueMap[index].LastUsed = KeQuerySystemTime().QuadPart;
        interfaceContext->QueueMap[index].IsActive = TRUE;
    }
    
    KeReleaseSpinLock(&interfaceContext->QueueMapLock, g_OldIrql);
    
    // Return mapped values
    *TrafficClass = trafficClass;
    *QueueIndex = queueIndex;
    
    return STATUS_SUCCESS;
}

/**
 * Validate hardware configuration internally
 */
static BOOLEAN
NetQoSValidateHardwareConfigInternal(
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    if (Config == NULL) {
        return FALSE;
    }
    
    // Validate traffic class count
    if (Config->TrafficClassCount == 0 || Config->TrafficClassCount > 8) {
        return FALSE;
    }
    
    // Validate queues per class
    if (Config->QueuesPerClass == 0 || Config->QueuesPerClass > 16) {
        return FALSE;
    }
    
    // Validate bandwidth allocation
    UINT64 totalBandwidth = 0;
    for (UINT32 i = 0; i < Config->TrafficClassCount; i++) {
        totalBandwidth += Config->BandwidthAllocation[i];
    }
    
    // Total bandwidth should be reasonable (not 0, not excessive)
    if (totalBandwidth == 0 || totalBandwidth > 1000000000000ULL) { // 1 Tbps
        return FALSE;
    }
    
    return TRUE;
}

/**
 * Hardware fallback worker routine
 */
static VOID
NetQoSHardwareFallbackWorker(
    _In_ PVOID Context
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT interfaceContext = (PNETQOS_HARDWARE_INTERFACE_CONTEXT)Context;
    LARGE_INTEGER currentTime;
    
    currentTime = KeQuerySystemTime();
    
    // Check if we should attempt to re-enable hardware acceleration
    if (interfaceContext->FallbackToSoftware) {
        LARGE_INTEGER timeSinceFallback;
        timeSinceFallback.QuadPart = currentTime.QuadPart - interfaceContext->LastFallbackCheck.QuadPart;
        
        // Wait at least 30 seconds before retrying
        if (timeSinceFallback.QuadPart > 30000000) { // 30 seconds in 100ns units
            NetQoSDbgPrint("Attempting to re-enable hardware acceleration for interface %u", 
                          interfaceContext->InterfaceIndex);
            
            // Try to re-enable hardware acceleration
            NTSTATUS status = NetQoSEnableHardwareAcceleration(interfaceContext->InterfaceIndex, TRUE);
            if (NT_SUCCESS(status)) {
                interfaceContext->FallbackToSoftware = FALSE;
                interfaceContext->Stats.FallbackToSoftware = FALSE;
                interfaceContext->Stats.HardwareAccelerationActive = TRUE;
                NetQoSDbgPrint("Hardware acceleration re-enabled for interface %u", 
                              interfaceContext->InterfaceIndex);
            }
        }
    }
    
    // Clean up expired queue mappings
    KeAcquireSpinLock(&interfaceContext->QueueMapLock, &g_OldIrql);
    for (UINT32 i = 0; i < interfaceContext->QueueMapCount; i++) {
        if (interfaceContext->QueueMap[i].IsActive) {
            LARGE_INTEGER timeSinceLastUsed;
            timeSinceLastUsed.QuadPart = currentTime.QuadPart - interfaceContext->QueueMap[i].LastUsed;
            
            // Mark as inactive if not used for 5 minutes
            if (timeSinceLastUsed.QuadPart > 3000000000) { // 5 minutes in 100ns units
                interfaceContext->QueueMap[i].IsActive = FALSE;
            }
        }
    }
    KeReleaseSpinLock(&interfaceContext->QueueMapLock, g_OldIrql);
}
