#include "netqos_common.h"
#include <ndis.h>
#include <ntddndis.h>

// Virtual miniport (MUX) implementation
// Provides ultimate control point for perfect ingress shaping and consistent offload handling

// Virtual miniport device name template
#define NETQOS_VIRTUAL_MINIPORT_NAME L"\\Device\\NetQoSVirtualMiniport"
#define NETQOS_VIRTUAL_MINIPORT_SYMBOLIC_LINK L"\\DosDevices\\NetQoSVirtualMiniport"

// Virtual miniport OID definitions
#define OID_VIRTUAL_MINIPORT_CUSTOM 0x00010205
#define OID_VIRTUAL_MINIPORT_QOS_CONFIG 0x00010206
#define OID_VIRTUAL_MINIPORT_STATS 0x00010207

// Virtual miniport packet processing context
typedef struct _NETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT {
    PNET_BUFFER_LIST NetBufferList;
    BOOLEAN IsIngress;
    UINT32 FlowHash;
    UINT32 Priority;
    UINT32 TrafficClass;
    LARGE_INTEGER Timestamp;
    BOOLEAN Processed;
    BOOLEAN Shaped;
    BOOLEAN Marked;
    BOOLEAN Segmented;
} NETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT, *PNETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT;

// Virtual miniport ingress/egress queues
typedef struct _NETQOS_VIRTUAL_MINIPORT_QUEUE {
    LIST_ENTRY PacketList;
    KSPIN_LOCK Lock;
    UINT32 PacketCount;
    UINT32 MaxPackets;
    UINT64 TotalBytes;
    UINT64 DroppedPackets;
    UINT64 DroppedBytes;
    KEVENT NotEmptyEvent;
    BOOLEAN IsActive;
} NETQOS_VIRTUAL_MINIPORT_QUEUE, *PNETQOS_VIRTUAL_MINIPORT_QUEUE;

// Virtual miniport interface mapping
typedef struct _NETQOS_VIRTUAL_MINIPORT_INTERFACE_MAP {
    NET_IFINDEX VirtualInterfaceIndex;
    NET_IFINDEX PhysicalInterfaceIndex;
    BOOLEAN IsAttached;
    BOOLEAN IsActive;
    UINT64 LinkSpeed;
    NET_IF_MEDIA_CONNECT_STATE MediaState;
    NET_IF_OPER_STATUS OperStatus;
    NDIS_MEDIUM MediumType;
    UINT32 MaxFrameSize;
    BOOLEAN SupportsOffloads;
    BOOLEAN SupportsHardwareQos;
    PNETQOS_HARDWARE_QOS_CAPABILITIES HardwareCapabilities;
    PNETQOS_HARDWARE_QOS_CONFIG HardwareConfig;
    PNETQOS_HARDWARE_QOS_STATS HardwareStats;
} NETQOS_VIRTUAL_MINIPORT_INTERFACE_MAP, *PNETQOS_VIRTUAL_MINIPORT_INTERFACE_MAP;

// Global virtual miniport state
static NETQOS_VIRTUAL_MINIPORT_CONTEXT g_VirtualMiniportContext = {0};
static NETQOS_VIRTUAL_MINIPORT_QUEUE g_IngressQueues[8] = {0}; // Per-traffic class ingress queues
static NETQOS_VIRTUAL_MINIPORT_QUEUE g_EgressQueues[8] = {0};  // Per-traffic class egress queues
static NETQOS_VIRTUAL_MINIPORT_INTERFACE_MAP g_InterfaceMap = {0};
static BOOLEAN g_VirtualMiniportInitialized = FALSE;
static KSPIN_LOCK g_VirtualMiniportLock;

// Forward declarations
static NTSTATUS NetQoSCreateVirtualMiniportDevice(VOID);
static NTSTATUS NetQoSDestroyVirtualMiniportDevice(VOID);
static NTSTATUS NetQoSRegisterVirtualMiniportWithNdis(VOID);
static NTSTATUS NetQoSUnregisterVirtualMiniportFromNdis(VOID);
static NTSTATUS NetQoSInitializeVirtualMiniportQueues(VOID);
static VOID NetQoSCleanupVirtualMiniportQueues(VOID);
static NTSTATUS NetQoSProcessVirtualMiniportPacketInternal(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNET_BUFFER_LIST NetBufferList, BOOLEAN IsIngress);
static PNET_BUFFER_LIST NetQoSGetVirtualMiniportPacketInternal(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, BOOLEAN IsIngress);
static NTSTATUS NetQoSMapVirtualMiniportToPhysicalInternal(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext, PNET_IFINDEX PhysicalInterface);
static NTSTATUS NetQoSValidateVirtualMiniportConfigInternal(PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext);
static VOID NetQoSVirtualMiniportWorkerThread(PVOID Context);
static NTSTATUS NetQoSVirtualMiniportOidRequest(PNDIS_OID_REQUEST NdisRequest);
static NTSTATUS NetQoSVirtualMiniportStatusIndication(PNDIS_STATUS_INDICATION StatusIndication);

// NDIS Miniport callback functions
NTSTATUS NetQoSVirtualMiniportInitialize(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext, PNDIS_HANDLE MiniportDriverContext);
NTSTATUS NetQoSVirtualMiniportHalt(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext);
NTSTATUS NetQoSVirtualMiniportStart(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext);
NTSTATUS NetQoSVirtualMiniportStop(PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext);

/**
 * Initialize virtual miniport system
 */
NTSTATUS
NetQoSInitializeVirtualMiniport(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NTSTATUS status;
    
    NetQoSDbgPrint("Initializing virtual miniport system");
    
    if (g_VirtualMiniportInitialized) {
        NetQoSDbgPrint("Virtual miniport already initialized");
        return STATUS_SUCCESS;
    }
    
    // Initialize global lock
    KeInitializeSpinLock(&g_VirtualMiniportLock);
    
    // Initialize virtual miniport context
    RtlZeroMemory(&g_VirtualMiniportContext, sizeof(g_VirtualMiniportContext));
    g_VirtualMiniportContext.IsAttached = FALSE;
    g_VirtualMiniportContext.IsPaused = TRUE;
    g_VirtualMiniportContext.IsRunning = FALSE;
    
    // Initialize interface mapping
    RtlZeroMemory(&g_InterfaceMap, sizeof(g_InterfaceMap));
    g_InterfaceMap.IsAttached = FALSE;
    g_InterfaceMap.IsActive = FALSE;
    
    // Initialize driver context virtual miniport fields
    DriverContext->VirtualMiniportEnabled = FALSE;
    DriverContext->VirtualMiniportSupported = TRUE; // Always supported in software
    RtlCopyMemory(&DriverContext->VirtualMiniportContext, &g_VirtualMiniportContext, sizeof(g_VirtualMiniportContext));
    RtlZeroMemory(&DriverContext->VirtualMiniportStats, sizeof(DriverContext->VirtualMiniportStats));
    
    // Initialize ingress/egress queues
    status = NetQoSInitializeVirtualMiniportQueues();
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to initialize virtual miniport queues: 0x%08X", status);
        return status;
    }
    
    // Create virtual miniport device
    status = NetQoSCreateVirtualMiniportDevice();
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to create virtual miniport device: 0x%08X", status);
        NetQoSCleanupVirtualMiniportQueues();
        return status;
    }
    
    // Register with NDIS
    status = NetQoSRegisterVirtualMiniportWithNdis();
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to register virtual miniport with NDIS: 0x%08X", status);
        NetQoSDestroyVirtualMiniportDevice();
        NetQoSCleanupVirtualMiniportQueues();
        return status;
    }
    
    g_VirtualMiniportInitialized = TRUE;
    NetQoSDbgPrint("Virtual miniport system initialized successfully");
    
    return STATUS_SUCCESS;
}

/**
 * Cleanup virtual miniport system
 */
VOID
NetQoSCleanupVirtualMiniport(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NetQoSDbgPrint("Cleaning up virtual miniport system");
    
    if (!g_VirtualMiniportInitialized) {
        return;
    }
    
    // Stop virtual miniport if running
    if (g_VirtualMiniportContext.IsRunning) {
        NetQoSStopVirtualMiniport(&g_VirtualMiniportContext);
    }
    
    // Detach from physical interface if attached
    if (g_VirtualMiniportContext.IsAttached) {
        NetQoSDetachVirtualMiniport(&g_VirtualMiniportContext);
    }
    
    // Unregister from NDIS
    NetQoSUnregisterVirtualMiniportFromNdis();
    
    // Destroy virtual miniport device
    NetQoSDestroyVirtualMiniportDevice();
    
    // Cleanup queues
    NetQoSCleanupVirtualMiniportQueues();
    
    // Reset driver context
    DriverContext->VirtualMiniportEnabled = FALSE;
    DriverContext->VirtualMiniportSupported = FALSE;
    
    g_VirtualMiniportInitialized = FALSE;
    NetQoSDbgPrint("Virtual miniport system cleaned up");
}

/**
 * Create virtual miniport instance
 */
NTSTATUS
NetQoSCreateVirtualMiniport(
    _Out_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT* MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    *MiniportContext = &g_VirtualMiniportContext;
    return STATUS_SUCCESS;
}

/**
 * Destroy virtual miniport instance
 */
NTSTATUS
NetQoSDestroyVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    UNREFERENCED_PARAMETER(MiniportContext);
    
    // Virtual miniport is global, so this is a no-op
    return STATUS_SUCCESS;
}

/**
 * Attach virtual miniport to physical interface
 */
NTSTATUS
NetQoSAttachVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ NET_IFINDEX PhysicalInterface
)
{
    NTSTATUS status;
    
    if (MiniportContext == NULL || PhysicalInterface == 0) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Attaching virtual miniport to physical interface %u", PhysicalInterface);
    
    // Map virtual miniport to physical interface
    status = NetQoSMapVirtualMiniportToPhysicalInternal(MiniportContext, PhysicalInterface);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to map virtual miniport to physical interface: 0x%08X", status);
        return status;
    }
    
    // Update interface mapping
    g_InterfaceMap.PhysicalInterfaceIndex = PhysicalInterface;
    g_InterfaceMap.IsAttached = TRUE;
    g_InterfaceMap.IsActive = TRUE;
    
    // Update virtual miniport context
    MiniportContext->IsAttached = TRUE;
    MiniportContext->InterfaceIndex = PhysicalInterface;
    
    NetQoSDbgPrint("Virtual miniport attached to physical interface %u", PhysicalInterface);
    return STATUS_SUCCESS;
}

/**
 * Detach virtual miniport from physical interface
 */
NTSTATUS
NetQoSDetachVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Detaching virtual miniport from physical interface");
    
    // Stop virtual miniport if running
    if (MiniportContext->IsRunning) {
        NetQoSStopVirtualMiniport(MiniportContext);
    }
    
    // Update interface mapping
    g_InterfaceMap.IsAttached = FALSE;
    g_InterfaceMap.IsActive = FALSE;
    
    // Update virtual miniport context
    MiniportContext->IsAttached = FALSE;
    MiniportContext->InterfaceIndex = 0;
    
    NetQoSDbgPrint("Virtual miniport detached from physical interface");
    return STATUS_SUCCESS;
}

/**
 * Start virtual miniport
 */
NTSTATUS
NetQoSStartVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    if (!MiniportContext->IsAttached) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Starting virtual miniport");
    
    // Validate configuration
    NTSTATUS status = NetQoSValidateVirtualMiniportConfigInternal(MiniportContext);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Virtual miniport configuration validation failed: 0x%08X", status);
        return status;
    }
    
    // Start worker thread for packet processing
    status = NetQoSStartVirtualMiniportWorkerThread(MiniportContext);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to start virtual miniport worker thread: 0x%08X", status);
        return status;
    }
    
    // Update state
    MiniportContext->IsRunning = TRUE;
    MiniportContext->IsPaused = FALSE;
    g_InterfaceMap.IsActive = TRUE;
    
    NetQoSDbgPrint("Virtual miniport started successfully");
    return STATUS_SUCCESS;
}

/**
 * Stop virtual miniport
 */
NTSTATUS
NetQoSStopVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Stopping virtual miniport");
    
    // Stop worker thread
    NetQoSStopVirtualMiniportWorkerThread(MiniportContext);
    
    // Update state
    MiniportContext->IsRunning = FALSE;
    MiniportContext->IsPaused = TRUE;
    g_InterfaceMap.IsActive = FALSE;
    
    NetQoSDbgPrint("Virtual miniport stopped successfully");
    return STATUS_SUCCESS;
}

/**
 * Pause virtual miniport
 */
NTSTATUS
NetQoSPauseVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Pausing virtual miniport");
    
    MiniportContext->IsPaused = TRUE;
    
    NetQoSDbgPrint("Virtual miniport paused");
    return STATUS_SUCCESS;
}

/**
 * Resume virtual miniport
 */
NTSTATUS
NetQoSResumeVirtualMiniport(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Resuming virtual miniport");
    
    MiniportContext->IsPaused = FALSE;
    
    NetQoSDbgPrint("Virtual miniport resumed");
    return STATUS_SUCCESS;
}

/**
 * Process packet through virtual miniport
 */
NTSTATUS
NetQoSProcessVirtualMiniportPacket(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ BOOLEAN IsIngress
)
{
    if (MiniportContext == NULL || NetBufferList == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    if (!MiniportContext->IsRunning || MiniportContext->IsPaused) {
        return STATUS_NOT_READY;
    }
    
    return NetQoSProcessVirtualMiniportPacketInternal(MiniportContext, NetBufferList, IsIngress);
}

/**
 * Get packet from virtual miniport
 */
PNET_BUFFER_LIST
NetQoSGetVirtualMiniportPacket(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ BOOLEAN IsIngress
)
{
    if (MiniportContext == NULL) {
        return NULL;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return NULL;
    }
    
    if (!MiniportContext->IsRunning || MiniportContext->IsPaused) {
        return NULL;
    }
    
    return NetQoSGetVirtualMiniportPacketInternal(MiniportContext, IsIngress);
}

/**
 * Get virtual miniport statistics
 */
NTSTATUS
NetQoSGetVirtualMiniportStats(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _Out_ PNETQOS_VIRTUAL_MINIPORT_STATS Stats
)
{
    if (MiniportContext == NULL || Stats == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    // Copy current statistics
    RtlCopyMemory(Stats, &g_VirtualMiniportContext.Stats, sizeof(*Stats));
    
    return STATUS_SUCCESS;
}

/**
 * Configure QoS for virtual miniport
 */
NTSTATUS
NetQoSConfigureVirtualMiniportQos(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    NTSTATUS status;
    
    if (MiniportContext == NULL || Config == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (!g_VirtualMiniportInitialized) {
        return STATUS_NOT_READY;
    }
    
    NetQoSDbgPrint("Configuring QoS for virtual miniport");
    
    // Validate configuration
    status = NetQoSValidateHardwareConfig(Config);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Hardware QoS configuration validation failed: 0x%08X", status);
        return status;
    }
    
    // Update hardware configuration
    if (MiniportContext->HardwareConfig != NULL) {
        RtlCopyMemory(MiniportContext->HardwareConfig, Config, sizeof(*Config));
    }
    
    // Apply configuration to queues
    status = NetQoSApplyQosConfigToQueues(Config);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to apply QoS configuration to queues: 0x%08X", status);
        return status;
    }
    
    NetQoSDbgPrint("QoS configured successfully for virtual miniport");
    return STATUS_SUCCESS;
}

/**
 * Map virtual miniport to physical interface
 */
NTSTATUS
NetQoSMapVirtualMiniportToPhysical(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ NET_IFINDEX PhysicalInterface
)
{
    return NetQoSMapVirtualMiniportToPhysicalInternal(MiniportContext, PhysicalInterface);
}

/**
 * Validate virtual miniport configuration
 */
NTSTATUS
NetQoSValidateVirtualMiniportConfig(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    return NetQoSValidateVirtualMiniportConfigInternal(MiniportContext);
}

// Internal helper functions

/**
 * Create virtual miniport device
 */
static NTSTATUS
NetQoSCreateVirtualMiniportDevice(
    VOID
)
{
    NTSTATUS status;
    UNICODE_STRING deviceName;
    UNICODE_STRING symbolicLinkName;
    PDEVICE_OBJECT deviceObject;
    
    NetQoSDbgPrint("Creating virtual miniport device");
    
    // Initialize device name
    RtlInitUnicodeString(&deviceName, NETQOS_VIRTUAL_MINIPORT_NAME);
    RtlInitUnicodeString(&symbolicLinkName, NETQOS_VIRTUAL_MINIPORT_SYMBOLIC_LINK);
    
    // Create device object
    status = IoCreateDevice(
        g_DriverObject,
        0,
        &deviceName,
        FILE_DEVICE_NETWORK,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &deviceObject
    );
    
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to create device object: 0x%08X", status);
        return status;
    }
    
    // Create symbolic link
    status = IoCreateSymbolicLink(&symbolicLinkName, &deviceName);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to create symbolic link: 0x%08X", status);
        IoDeleteDevice(deviceObject);
        return status;
    }
    
    // Store device object in context
    g_VirtualMiniportContext.NdisMiniportHandle = (NDIS_HANDLE)deviceObject;
    
    NetQoSDbgPrint("Virtual miniport device created successfully");
    return STATUS_SUCCESS;
}

/**
 * Destroy virtual miniport device
 */
static NTSTATUS
NetQoSDestroyVirtualMiniportDevice(
    VOID
)
{
    UNICODE_STRING symbolicLinkName;
    PDEVICE_OBJECT deviceObject;
    
    NetQoSDbgPrint("Destroying virtual miniport device");
    
    // Remove symbolic link
    RtlInitUnicodeString(&symbolicLinkName, NETQOS_VIRTUAL_MINIPORT_SYMBOLIC_LINK);
    IoDeleteSymbolicLink(&symbolicLinkName);
    
    // Delete device object
    deviceObject = (PDEVICE_OBJECT)g_VirtualMiniportContext.NdisMiniportHandle;
    if (deviceObject != NULL) {
        IoDeleteDevice(deviceObject);
        g_VirtualMiniportContext.NdisMiniportHandle = NULL;
    }
    
    NetQoSDbgPrint("Virtual miniport device destroyed");
    return STATUS_SUCCESS;
}

/**
 * Register virtual miniport with NDIS
 */
static NTSTATUS
NetQoSRegisterVirtualMiniportWithNdis(
    VOID
)
{
    NTSTATUS status;
    NDIS_MINIPORT_DRIVER_CHARACTERISTICS miniportCharacteristics;
    
    NetQoSDbgPrint("Registering virtual miniport with NDIS");
    
    // Initialize miniport characteristics
    RtlZeroMemory(&miniportCharacteristics, sizeof(miniportCharacteristics));
    miniportCharacteristics.Header.Type = NDIS_OBJECT_TYPE_MINIPORT_DRIVER_CHARACTERISTICS;
    miniportCharacteristics.Header.Size = sizeof(miniportCharacteristics);
    miniportCharacteristics.Header.Revision = NDIS_MINIPORT_DRIVER_CHARACTERISTICS_REVISION_1;
    
    // Set required callbacks
    miniportCharacteristics.InitializeHandler = NetQoSVirtualMiniportInitialize;
    miniportCharacteristics.HaltHandler = NetQoSVirtualMiniportHalt;
    miniportCharacteristics.StartHandler = NetQoSVirtualMiniportStart;
    miniportCharacteristics.StopHandler = NetQoSVirtualMiniportStop;
    miniportCharacteristics.OidRequestHandler = NetQoSVirtualMiniportOidRequest;
    miniportCharacteristics.StatusHandler = NetQoSVirtualMiniportStatusIndication;
    
    // Register with NDIS
    status = NdisMRegisterMiniportDriver(
        g_DriverObject,
        NULL,
        &miniportCharacteristics,
        &g_VirtualMiniportContext.NdisMiniportHandle
    );
    
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to register with NDIS: 0x%08X", status);
        return status;
    }
    
    NetQoSDbgPrint("Virtual miniport registered with NDIS successfully");
    return STATUS_SUCCESS;
}

/**
 * Unregister virtual miniport from NDIS
 */
static NTSTATUS
NetQoSUnregisterVirtualMiniportFromNdis(
    VOID
)
{
    NetQoSDbgPrint("Unregistering virtual miniport from NDIS");
    
    if (g_VirtualMiniportContext.NdisMiniportHandle != NULL) {
        NdisMDeregisterMiniportDriver(g_VirtualMiniportContext.NdisMiniportHandle);
        g_VirtualMiniportContext.NdisMiniportHandle = NULL;
    }
    
    NetQoSDbgPrint("Virtual miniport unregistered from NDIS");
    return STATUS_SUCCESS;
}

/**
 * Initialize virtual miniport queues
 */
static NTSTATUS
NetQoSInitializeVirtualMiniportQueues(
    VOID
)
{
    NetQoSDbgPrint("Initializing virtual miniport queues");
    
    // Initialize ingress queues
    for (UINT32 i = 0; i < 8; i++) {
        InitializeListHead(&g_IngressQueues[i].PacketList);
        KeInitializeSpinLock(&g_IngressQueues[i].Lock);
        g_IngressQueues[i].PacketCount = 0;
        g_IngressQueues[i].MaxPackets = NETQOS_MAX_QUEUE_SIZE;
        g_IngressQueues[i].TotalBytes = 0;
        g_IngressQueues[i].DroppedPackets = 0;
        g_IngressQueues[i].DroppedBytes = 0;
        KeInitializeEvent(&g_IngressQueues[i].NotEmptyEvent, NotificationEvent, FALSE);
        g_IngressQueues[i].IsActive = TRUE;
    }
    
    // Initialize egress queues
    for (UINT32 i = 0; i < 8; i++) {
        InitializeListHead(&g_EgressQueues[i].PacketList);
        KeInitializeSpinLock(&g_EgressQueues[i].Lock);
        g_EgressQueues[i].PacketCount = 0;
        g_EgressQueues[i].MaxPackets = NETQOS_MAX_QUEUE_SIZE;
        g_EgressQueues[i].TotalBytes = 0;
        g_EgressQueues[i].DroppedPackets = 0;
        g_EgressQueues[i].DroppedBytes = 0;
        KeInitializeEvent(&g_EgressQueues[i].NotEmptyEvent, NotificationEvent, FALSE);
        g_EgressQueues[i].IsActive = TRUE;
    }
    
    NetQoSDbgPrint("Virtual miniport queues initialized successfully");
    return STATUS_SUCCESS;
}

/**
 * Cleanup virtual miniport queues
 */
static VOID
NetQoSCleanupVirtualMiniportQueues(
    VOID
)
{
    NetQoSDbgPrint("Cleaning up virtual miniport queues");
    
    // Cleanup ingress queues
    for (UINT32 i = 0; i < 8; i++) {
        // Free any remaining packets
        PLIST_ENTRY entry;
        while (!IsListEmpty(&g_IngressQueues[i].PacketList)) {
            entry = RemoveHeadList(&g_IngressQueues[i].PacketList);
            // Free packet context
            PNETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT packetContext = CONTAINING_RECORD(entry, NETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT, ListEntry);
            ExFreePoolWithTag(packetContext, NETQOS_POOL_TAG);
        }
    }
    
    // Cleanup egress queues
    for (UINT32 i = 0; i < 8; i++) {
        // Free any remaining packets
        PLIST_ENTRY entry;
        while (!IsListEmpty(&g_EgressQueues[i].PacketList)) {
            entry = RemoveHeadList(&g_EgressQueues[i].PacketList);
            // Free packet context
            PNETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT packetContext = CONTAINING_RECORD(entry, NETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT, ListEntry);
            ExFreePoolWithTag(packetContext, NETQOS_POOL_TAG);
        }
    }
    
    NetQoSDbgPrint("Virtual miniport queues cleaned up");
}

/**
 * Process packet through virtual miniport (internal implementation)
 */
static NTSTATUS
NetQoSProcessVirtualMiniportPacketInternal(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ BOOLEAN IsIngress
)
{
    NTSTATUS status;
    PNETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT packetContext;
    PNETQOS_VIRTUAL_MINIPORT_QUEUE* queueArray;
    UINT32 trafficClass;
    UINT32 flowHash;
    
    // Allocate packet context
    packetContext = (PNETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(NETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT), NETQOS_POOL_TAG);
    
    if (packetContext == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Initialize packet context
    packetContext->NetBufferList = NetBufferList;
    packetContext->IsIngress = IsIngress;
    packetContext->Timestamp = KeQuerySystemTime();
    packetContext->Processed = FALSE;
    packetContext->Shaped = FALSE;
    packetContext->Marked = FALSE;
    packetContext->Segmented = FALSE;
    
    // Calculate flow hash and determine traffic class
    flowHash = NetQoSCalculatePacketFlowHash(NetBufferList);
    packetContext->FlowHash = flowHash;
    
    // Determine traffic class based on packet priority
    trafficClass = NetQoSGetPacketPriority(NetBufferList) % 8;
    packetContext->TrafficClass = trafficClass;
    packetContext->Priority = NetQoSGetPacketPriority(NetBufferList);
    
    // Select appropriate queue array
    queueArray = IsIngress ? g_IngressQueues : g_EgressQueues;
    
    // Enqueue packet
    KeAcquireSpinLock(&queueArray[trafficClass].Lock, &g_OldIrql);
    
    if (queueArray[trafficClass].PacketCount < queueArray[trafficClass].MaxPackets) {
        // Add to queue
        InsertTailList(&queueArray[trafficClass].PacketList, &packetContext->ListEntry);
        queueArray[trafficClass].PacketCount++;
        queueArray[trafficClass].TotalBytes += NetQoSGetPacketSize(NetBufferList);
        
        // Signal that queue is not empty
        KeSetEvent(&queueArray[trafficClass].NotEmptyEvent, IO_NO_INCREMENT, FALSE);
        
        // Update statistics
        if (IsIngress) {
            g_VirtualMiniportContext.Stats.PacketsReceived++;
            g_VirtualMiniportContext.Stats.BytesReceived += NetQoSGetPacketSize(NetBufferList);
        } else {
            g_VirtualMiniportContext.Stats.PacketsTransmitted++;
            g_VirtualMiniportContext.Stats.BytesTransmitted += NetQoSGetPacketSize(NetBufferList);
        }
        
        status = STATUS_SUCCESS;
    } else {
        // Queue is full, drop packet
        queueArray[trafficClass].DroppedPackets++;
        queueArray[trafficClass].DroppedBytes += NetQoSGetPacketSize(NetBufferList);
        
        // Update statistics
        g_VirtualMiniportContext.Stats.PacketsDropped++;
        
        // Free packet context
        ExFreePoolWithTag(packetContext, NETQOS_POOL_TAG);
        
        status = STATUS_QUEUE_FULL;
    }
    
    KeReleaseSpinLock(&queueArray[trafficClass].Lock, g_OldIrql);
    
    return status;
}

/**
 * Get packet from virtual miniport (internal implementation)
 */
static PNET_BUFFER_LIST
NetQoSGetVirtualMiniportPacketInternal(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ BOOLEAN IsIngress
)
{
    PNETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT packetContext;
    PNETQOS_VIRTUAL_MINIPORT_QUEUE* queueArray;
    PNET_BUFFER_LIST netBufferList;
    PLIST_ENTRY entry;
    UINT32 trafficClass;
    
    // Select appropriate queue array
    queueArray = IsIngress ? g_IngressQueues : g_EgressQueues;
    
    // Try to get packet from highest priority non-empty queue
    for (trafficClass = 0; trafficClass < 8; trafficClass++) {
        if (queueArray[trafficClass].PacketCount > 0) {
            KeAcquireSpinLock(&queueArray[trafficClass].Lock, &g_OldIrql);
            
            if (queueArray[trafficClass].PacketCount > 0) {
                // Remove packet from queue
                entry = RemoveHeadList(&queueArray[trafficClass].PacketList);
                packetContext = CONTAINING_RECORD(entry, NETQOS_VIRTUAL_MINIPORT_PACKET_CONTEXT, ListEntry);
                
                // Update queue statistics
                queueArray[trafficClass].PacketCount--;
                queueArray[trafficClass].TotalBytes -= NetQoSGetPacketSize(packetContext->NetBufferList);
                
                KeReleaseSpinLock(&queueArray[trafficClass].Lock, g_OldIrql);
                
                // Extract net buffer list
                netBufferList = packetContext->NetBufferList;
                
                // Free packet context
                ExFreePoolWithTag(packetContext, NETQOS_POOL_TAG);
                
                return netBufferList;
            }
            
            KeReleaseSpinLock(&queueArray[trafficClass].Lock, g_OldIrql);
        }
    }
    
    // No packets available
    return NULL;
}

/**
 * Map virtual miniport to physical interface (internal implementation)
 */
static NTSTATUS
NetQoSMapVirtualMiniportToPhysicalInternal(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext,
    _In_ NET_IFINDEX PhysicalInterface
)
{
    NTSTATUS status;
    NET_IF_MEDIA_CONNECT_STATE mediaState;
    NET_IF_OPER_STATUS operStatus;
    UINT64 linkSpeed;
    
    NetQoSDbgPrint("Mapping virtual miniport to physical interface %u", PhysicalInterface);
    
    // Get physical interface properties
    status = NetQoSGetInterfaceProperties(PhysicalInterface, &mediaState, &operStatus, &linkSpeed);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to get interface properties: 0x%08X", status);
        return status;
    }
    
    // Check if interface is suitable for virtual miniport
    if (operStatus != NetIfOperStatusUp) {
        NetQoSDbgPrint("Physical interface %u is not operational", PhysicalInterface);
        return STATUS_NOT_READY;
    }
    
    // Update interface mapping
    g_InterfaceMap.PhysicalInterfaceIndex = PhysicalInterface;
    g_InterfaceMap.LinkSpeed = linkSpeed;
    g_InterfaceMap.MediaState = mediaState;
    g_InterfaceMap.OperStatus = operStatus;
    
    // Probe hardware capabilities
    if (MiniportContext->HardwareCapabilities != NULL) {
        status = NetQoSProbeHardwareCapabilities(PhysicalInterface, MiniportContext->HardwareCapabilities);
        if (NT_SUCCESS(status)) {
            g_InterfaceMap.SupportsHardwareQos = TRUE;
            g_InterfaceMap.HardwareCapabilities = MiniportContext->HardwareCapabilities;
        }
    }
    
    NetQoSDbgPrint("Virtual miniport mapped to physical interface %u successfully", PhysicalInterface);
    return STATUS_SUCCESS;
}

/**
 * Validate virtual miniport configuration (internal implementation)
 */
static NTSTATUS
NetQoSValidateVirtualMiniportConfigInternal(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Check if virtual miniport is attached
    if (!MiniportContext->IsAttached) {
        return STATUS_NOT_READY;
    }
    
    // Check if physical interface is operational
    if (g_InterfaceMap.OperStatus != NetIfOperStatusUp) {
        return STATUS_NOT_READY;
    }
    
    // Validate hardware configuration if present
    if (MiniportContext->HardwareConfig != NULL) {
        NTSTATUS status = NetQoSValidateHardwareConfig(MiniportContext->HardwareConfig);
        if (!NT_SUCCESS(status)) {
            return status;
        }
    }
    
    return STATUS_SUCCESS;
}

/**
 * Virtual miniport worker thread
 */
static VOID
NetQoSVirtualMiniportWorkerThread(
    _In_ PVOID Context
)
{
    PNETQOS_VIRTUAL_MINIPORT_CONTEXT miniportContext = (PNETQOS_VIRTUAL_MINIPORT_CONTEXT)Context;
    PNET_BUFFER_LIST netBufferList;
    LARGE_INTEGER timeout;
    
    NetQoSDbgPrint("Virtual miniport worker thread started");
    
    // Set timeout for queue operations
    timeout.QuadPart = -10000; // 1ms in 100ns units
    
    while (miniportContext->IsRunning && !miniportContext->IsPaused) {
        // Process ingress packets
        netBufferList = NetQoSGetVirtualMiniportPacket(miniportContext, TRUE);
        if (netBufferList != NULL) {
            // Process ingress packet
            NetQoSProcessIngressPacket(netBufferList);
        }
        
        // Process egress packets
        netBufferList = NetQoSGetVirtualMiniportPacket(miniportContext, FALSE);
        if (netBufferList != NULL) {
            // Process egress packet
            NetQoSProcessEgressPacket(netBufferList);
        }
        
        // Yield CPU if no work
        if (netBufferList == NULL) {
            KeDelayExecutionThread(KernelMode, FALSE, &timeout);
        }
    }
    
    NetQoSDbgPrint("Virtual miniport worker thread stopped");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/**
 * Handle OID requests for virtual miniport
 */
static NTSTATUS
NetQoSVirtualMiniportOidRequest(
    _In_ PNDIS_OID_REQUEST NdisRequest
)
{
    NTSTATUS status = STATUS_SUCCESS;
    
    switch (NdisRequest->DATA.QUERY_INFORMATION.Oid) {
        case OID_VIRTUAL_MINIPORT_CUSTOM:
            // Handle custom OID
            break;
            
        case OID_VIRTUAL_MINIPORT_QOS_CONFIG:
            // Handle QoS configuration OID
            break;
            
        case OID_VIRTUAL_MINIPORT_STATS:
            // Handle statistics OID
            break;
            
        default:
            status = STATUS_NOT_SUPPORTED;
            break;
    }
    
    return status;
}

/**
 * Handle status indications for virtual miniport
 */
static NTSTATUS
NetQoSVirtualMiniportStatusIndication(
    _In_ PNDIS_STATUS_INDICATION StatusIndication
)
{
    // Handle status indications from NDIS
    switch (StatusIndication->StatusCode) {
        case NDIS_STATUS_MEDIA_CONNECT:
            // Media connected
            break;
            
        case NDIS_STATUS_MEDIA_DISCONNECT:
            // Media disconnected
            break;
            
        case NDIS_STATUS_LINK_STATE:
            // Link state changed
            break;
            
        default:
            break;
    }
    
    return STATUS_SUCCESS;
}

//
// NDIS Miniport callback functions
//

/**
 * Initialize virtual miniport adapter
 */
NTSTATUS
NetQoSVirtualMiniportInitialize(
    _In_ PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext,
    _In_ PNDIS_HANDLE MiniportDriverContext
)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    UNREFERENCED_PARAMETER(MiniportDriverContext);
    
    NetQoSDbgPrint("Virtual miniport adapter initialized");
    return STATUS_SUCCESS;
}

/**
 * Halt virtual miniport adapter
 */
NTSTATUS
NetQoSVirtualMiniportHalt(
    _In_ PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext
)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    
    NetQoSDbgPrint("Virtual miniport adapter halted");
    return STATUS_SUCCESS;
}

/**
 * Start virtual miniport adapter
 */
NTSTATUS
NetQoSVirtualMiniportStart(
    _In_ PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext
)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    
    NetQoSDbgPrint("Virtual miniport adapter started");
    return STATUS_SUCCESS;
}

/**
 * Stop virtual miniport adapter
 */
NTSTATUS
NetQoSVirtualMiniportStop(
    _In_ PNDIS_MINIPORT_ADAPTER_CONTEXT MiniportAdapterContext
)
{
    UNREFERENCED_PARAMETER(MiniportAdapterContext);
    
    NetQoSDbgPrint("Virtual miniport adapter stopped");
    return STATUS_SUCCESS;
}
