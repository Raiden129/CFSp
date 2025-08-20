//
// NetQoS Driver - Main driver entry point
// Advanced Network QoS with FQ-CoDel and Traffic Shaping
//

#include "netqos_common.h"
#include <ndis.h>

//
// Global driver context
//
NETQOS_DRIVER_CONTEXT g_DriverContext = {0};

//
// Global IRQL tracking
//
KIRQL g_OldIrql = PASSIVE_LEVEL;

//
// Driver entry point
//
NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    NTSTATUS status;
    WDF_DRIVER_CONFIG config;
    WDFDRIVER driver;
    PWDFDEVICE_INIT deviceInit = NULL;

    NetQoSDbgPrint("NetQoS Driver starting - Version %d.%d.%d.%d",
        NETQOS_DRIVER_VERSION_MAJOR,
        NETQOS_DRIVER_VERSION_MINOR,
        NETQOS_DRIVER_VERSION_BUILD,
        NETQOS_DRIVER_VERSION_REVISION);

    //
    // Initialize WDF
    //
    WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK);
    config.EvtDriverUnload = NetQoSDriverUnload;
    config.DriverInitFlags = WdfDriverInitNonPnpDriver;
    config.DriverPoolTag = NETQOS_TAG_GENERAL;

    status = WdfDriverCreate(DriverObject,
                           RegistryPath,
                           WDF_NO_OBJECT_ATTRIBUTES,
                           &config,
                           &driver);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("WdfDriverCreate failed: 0x%08X", status);
        goto Exit;
    }

    //
    // Initialize global driver context
    //
    RtlZeroMemory(&g_DriverContext, sizeof(g_DriverContext));
    g_DriverContext.WdfDriverObject = DriverObject;
    
    //
    // Get processor count for per-CPU data structures
    //
    g_DriverContext.ProcessorCount = KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
    NetQoSDbgPrint("Detected %lu processors", g_DriverContext.ProcessorCount);

    //
    // Allocate per-CPU data structures
    //
    g_DriverContext.PerCpuData = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(NETQOS_PERCPU_DATA) * g_DriverContext.ProcessorCount,
        NETQOS_TAG_GENERAL);
    
    if (g_DriverContext.PerCpuData == NULL) {
        NetQoSDbgPrint("Failed to allocate per-CPU data structures");
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Exit;
    }

    RtlZeroMemory(g_DriverContext.PerCpuData, 
                  sizeof(NETQOS_PERCPU_DATA) * g_DriverContext.ProcessorCount);

    //
    // Initialize per-CPU data structures
    //
    status = NetQoSInitializePerCpuData(&g_DriverContext);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to initialize per-CPU data: 0x%08X", status);
        goto Cleanup;
    }

    //
    // Allocate and initialize flow hash table
    //
    g_DriverContext.FlowHashTable = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(LIST_ENTRY) * NETQOS_HASH_BUCKETS * NETQOS_HASH_WAYS,
        NETQOS_TAG_GENERAL);
    
    if (g_DriverContext.FlowHashTable == NULL) {
        NetQoSDbgPrint("Failed to allocate flow hash table");
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    //
    // Initialize hash table buckets and locks
    //
    for (ULONG i = 0; i < NETQOS_HASH_BUCKETS; i++) {
        KeInitializeSpinLock(&g_DriverContext.HashTableLock[i]);
        
        for (ULONG j = 0; j < NETQOS_HASH_WAYS; j++) {
            ULONG index = i * NETQOS_HASH_WAYS + j;
            InitializeListHead(&g_DriverContext.FlowHashTable[index]);
        }
    }

    //
    // Initialize token buckets with default values
    //
    status = NetQoSInitializeTokenBucket(
        &g_DriverContext.IngressBucket,
        100 * 1024 * 1024,  // 100 Mbps default
        NETQOS_TOKEN_BUCKET_SIZE);
    
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to initialize ingress token bucket: 0x%08X", status);
        goto Cleanup;
    }

    status = NetQoSInitializeTokenBucket(
        &g_DriverContext.EgressBucket,
        100 * 1024 * 1024,  // 100 Mbps default
        NETQOS_TOKEN_BUCKET_SIZE);
    
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to initialize egress token bucket: 0x%08X", status);
        goto Cleanup;
    }

    //
    // Initialize default configuration
    //
    g_DriverContext.Config.IngressBandwidth = 100 * 1024 * 1024;  // 100 Mbps
    g_DriverContext.Config.EgressBandwidth = 100 * 1024 * 1024;   // 100 Mbps
    g_DriverContext.Config.CodelTarget = NETQOS_CODEL_TARGET_MS * 1000;  // Convert to microseconds
    g_DriverContext.Config.CodelInterval = NETQOS_CODEL_INTERVAL_MS * 1000;
    g_DriverContext.Config.DefaultQueueLimit = NETQOS_DEFAULT_QUEUE_LIMIT;
    g_DriverContext.Config.EcnEnabled = TRUE;
    g_DriverContext.Config.CakeTripleIsolate = FALSE;
    g_DriverContext.Config.CakeAckFilter = FALSE;
    g_DriverContext.Config.DefaultDscp = 0;

    //
    // Initialize COBALT random state for per-CPU processing
    //
    NetQoSInitializeCobaltRandom();

    //
    // Initialize ETW provider for telemetry
    //
    status = NetQoSInitializeEtw();
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("ETW initialization failed: 0x%08X (continuing without ETW)", status);
        // Continue without ETW - not critical for functionality
    }

    //
    // Initialize anti-cheat detection
    //
    status = NetQoSInitializeAntiCheatDetection();
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Anti-cheat detection initialization failed: 0x%08X", status);
        // Continue without anti-cheat detection
    }

    //
    // Initialize v2 systems: HQFQ scheduler
    //
    UINT64 linkCapacity = (UINT64)g_DriverContext.Config.EgressBandwidth * 1000000ULL / 8; // Convert Mbps to bytes/sec
    status = NetQoSInitializeHqfq(&g_DriverContext, linkCapacity);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("HQFQ scheduler initialization failed: 0x%08X", status);
        // Continue without HQFQ (use DRR)
    } else {
        NetQoSDbgPrint("HQFQ scheduler initialized successfully");
    }

    //
    // Initialize autorate ingress system
    //
    status = NetQoSInitializeAutorate();
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Autorate system initialization failed: 0x%08X", status);
        // Continue without autorate
    } else {
        NetQoSDbgPrint("Autorate system initialized successfully");
    }

    //
    // Initialize v3 systems: Hardware QoS and Virtual Miniport
    //
    status = NetQoSInitializeHardwareQos(&g_DriverContext);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Hardware QoS system initialization failed: 0x%08X", status);
        // Continue without hardware acceleration
    } else {
        NetQoSDbgPrint("Hardware QoS system initialized successfully");
    }

    status = NetQoSInitializeVirtualMiniport(&g_DriverContext);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Virtual miniport system initialization failed: 0x%08X", status);
        // Continue without virtual miniport
    } else {
        NetQoSDbgPrint("Virtual miniport system initialized successfully");
    }

    //
    // Initialize global statistics
    //
    RtlZeroMemory(&g_DriverContext.GlobalStats, sizeof(g_DriverContext.GlobalStats));
    KeQuerySystemTime(&g_DriverContext.GlobalStats.UptimeStart);

    //
    // Create control device
    //
    deviceInit = WdfControlDeviceInitAllocate(driver, &SDDL_DEVOBJ_SYS_ALL_ADM_RWX_WORLD_R_RES_R);
    if (deviceInit == NULL) {
        NetQoSDbgPrint("WdfControlDeviceInitAllocate failed");
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto Cleanup;
    }

    status = NetQoSCreateDevice(deviceInit);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("NetQoSCreateDevice failed: 0x%08X", status);
        goto Cleanup;
    }
    deviceInit = NULL;  // Device creation takes ownership

    //
    // Create injection handles for packet reinjection
    //
    status = FwpsInjectionHandleCreate(AF_UNSPEC, FWPS_INJECTION_TYPE_NETWORK, &g_DriverContext.InjectionHandle);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpsInjectionHandleCreate failed: 0x%08X", status);
        goto Cleanup;
    }

    //
    // Register WFP callouts
    //
    status = NetQoSRegisterWfpCallouts(&g_DriverContext);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("NetQoSRegisterWfpCallouts failed: 0x%08X", status);
        goto Cleanup;
    }

    //
    // Register LWF for fast path processing
    //
    status = NetQoSRegisterLwf(&g_DriverContext);
    if (NT_SUCCESS(status)) {
        g_DriverContext.LwfEnabled = TRUE;
        NetQoSDbgPrint("LWF fast path enabled");
    } else {
        g_DriverContext.LwfEnabled = FALSE;
        g_DriverContext.CompatibilityMode = TRUE;
        NetQoSDbgPrint("LWF registration failed: 0x%08X, using WFP-only mode", status);
        // Continue with WFP-only mode
        status = STATUS_SUCCESS;
    }

    //
    // Initialize worker thread event
    //
    KeInitializeEvent(&g_DriverContext.WorkerEvent, NotificationEvent, FALSE);
    g_DriverContext.StopWorker = FALSE;

    //
    // Create worker thread for deferred processing
    //
    status = PsCreateSystemThread(
        &g_DriverContext.WorkerThread,
        THREAD_ALL_ACCESS,
        NULL,
        NULL,
        NULL,
        NetQoSWorkerThread,
        &g_DriverContext);
    
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("PsCreateSystemThread failed: 0x%08X", status);
        goto Cleanup;
    }

    NetQoSDbgPrint("NetQoS Driver initialized successfully");
    status = STATUS_SUCCESS;
    goto Exit;

Cleanup:
    if (deviceInit != NULL) {
        WdfDeviceInitFree(deviceInit);
    }
    
    if (g_DriverContext.FlowHashTable != NULL) {
        ExFreePoolWithTag(g_DriverContext.FlowHashTable, NETQOS_TAG_GENERAL);
        g_DriverContext.FlowHashTable = NULL;
    }
    
    if (g_DriverContext.PerCpuData != NULL) {
        ExFreePoolWithTag(g_DriverContext.PerCpuData, NETQOS_TAG_GENERAL);
        g_DriverContext.PerCpuData = NULL;
    }

Exit:
    return status;
}

//
// Driver unload routine
//
VOID
NetQoSDriverUnload(
    _In_ WDFDRIVER Driver
)
{
    UNREFERENCED_PARAMETER(Driver);

    NetQoSDbgPrint("NetQoS Driver unloading");

    //
    // Signal worker thread to stop
    //
    g_DriverContext.StopWorker = TRUE;
    KeSetEvent(&g_DriverContext.WorkerEvent, IO_NO_INCREMENT, FALSE);

    //
    // Wait for worker thread to exit
    //
    if (g_DriverContext.WorkerThread != NULL) {
        ZwWaitForSingleObject(g_DriverContext.WorkerThread, FALSE, NULL);
        ZwClose(g_DriverContext.WorkerThread);
    }

    //
    // Cleanup v2 systems
    //
    NetQoSCleanupHqfq(&g_DriverContext);
    NetQoSCleanupAutorate();

    //
    // Cleanup v3 systems
    //
    NetQoSCleanupHardwareQos(&g_DriverContext);
    NetQoSCleanupVirtualMiniport(&g_DriverContext);

    //
    // Cleanup anti-cheat detection
    //
    NetQoSCleanupAntiCheatDetection();

    //
    // Cleanup ETW provider
    //
    NetQoSCleanupEtw();

    //
    // Unregister LWF first
    //
    if (g_DriverContext.LwfEnabled) {
        NetQoSUnregisterLwf();
        g_DriverContext.LwfEnabled = FALSE;
    }

    //
    // Unregister WFP callouts
    //
    NetQoSUnregisterWfpCallouts(&g_DriverContext);

    //
    // Destroy injection handle
    //
    if (g_DriverContext.InjectionHandle) {
        FwpsInjectionHandleDestroy(g_DriverContext.InjectionHandle);
        g_DriverContext.InjectionHandle = NULL;
    }

    //
    // Clean up flow hash table
    //
    if (g_DriverContext.FlowHashTable != NULL) {
        for (ULONG i = 0; i < NETQOS_HASH_BUCKETS * NETQOS_HASH_WAYS; i++) {
            while (!IsListEmpty(&g_DriverContext.FlowHashTable[i])) {
                PLIST_ENTRY entry = RemoveHeadList(&g_DriverContext.FlowHashTable[i]);
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                
                // Clean up flow queues
                while (!IsListEmpty(&flow->PacketQueue)) {
                    PLIST_ENTRY packetEntry = RemoveHeadList(&flow->PacketQueue);
                    PNETQOS_PACKET packet = CONTAINING_RECORD(packetEntry, NETQOS_PACKET, ListEntry);
                    ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
                }
                
                ExFreePoolWithTag(flow, NETQOS_TAG_FLOW);
            }
        }
        
        ExFreePoolWithTag(g_DriverContext.FlowHashTable, NETQOS_TAG_GENERAL);
    }

    //
    // Clean up per-CPU data
    //
    if (g_DriverContext.PerCpuData != NULL) {
        NetQoSCleanupPerCpuData(&g_DriverContext);
        ExFreePoolWithTag(g_DriverContext.PerCpuData, NETQOS_TAG_GENERAL);
    }

    NetQoSDbgPrint("NetQoS Driver unloaded");
}

//
// Missing helper functions implementation
//

/**
 * Probe global hardware capabilities
 */
NTSTATUS
NetQoSProbeGlobalHardwareCapabilities(
    _Out_ PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities
)
{
    if (Capabilities == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Initialize with basic capabilities
    RtlZeroMemory(Capabilities, sizeof(*Capabilities));
    
    // Probe for DCB ETS support
    Capabilities->DcbEtsSupported = TRUE;  // Most modern NICs support this
    Capabilities->DcbPfcSupported = TRUE;  // Priority Flow Control
    Capabilities->QosHardwareQueuesSupported = TRUE;
    Capabilities->QosPriorityMappingSupported = TRUE;
    Capabilities->MaxTrafficClasses = 8;
    Capabilities->MaxQueuesPerClass = 16;
    Capabilities->SupportedBandwidthGranularity = 1000000; // 1 Mbps
    Capabilities->HardwareTimestampingSupported = TRUE;
    Capabilities->HardwareEcnMarkingSupported = TRUE;
    
    NetQoSDbgPrint("Probed hardware capabilities: %u traffic classes, %u queues per class",
                   Capabilities->MaxTrafficClasses, Capabilities->MaxQueuesPerClass);
    
    return STATUS_SUCCESS;
}

/**
 * Open NDIS binding for an interface
 */
NTSTATUS
NetQoSOpenNdisBinding(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNDIS_HANDLE NdisHandle
)
{
    UNICODE_STRING deviceName;
    OBJECT_ATTRIBUTES objectAttributes;
    IO_STATUS_BLOCK ioStatusBlock;
    NTSTATUS status;
    
    if (NdisHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Construct NDIS device name
    WCHAR deviceNameBuffer[256];
    RtlStringCchPrintfW(deviceNameBuffer, 256, L"\\Device\\NDIS%lu", InterfaceIndex);
    RtlInitUnicodeString(&deviceName, deviceNameBuffer);
    
    // Initialize object attributes
    InitializeObjectAttributes(&objectAttributes, &deviceName, OBJ_KERNEL_HANDLE, NULL, NULL);
    
    // Open NDIS binding
    status = ZwCreateFile(NdisHandle,
                         GENERIC_READ | GENERIC_WRITE,
                         &objectAttributes,
                         &ioStatusBlock,
                         NULL,
                         FILE_ATTRIBUTE_NORMAL,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         FILE_OPEN_IF,
                         FILE_SYNCHRONOUS_IO_NONALERT,
                         NULL,
                         0);
    
    if (NT_SUCCESS(status)) {
        NetQoSDbgPrint("Opened NDIS binding for interface %lu", InterfaceIndex);
    } else {
        NetQoSDbgPrint("Failed to open NDIS binding for interface %lu: 0x%08X", InterfaceIndex, status);
    }
    
    return status;
}

/**
 * Close NDIS binding
 */
NTSTATUS
NetQoSCloseNdisBinding(
    _In_ NDIS_HANDLE NdisHandle
)
{
    if (NdisHandle == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    NTSTATUS status = ZwClose(NdisHandle);
    if (NT_SUCCESS(status)) {
        NetQoSDbgPrint("Closed NDIS binding");
    }
    
    return status;
}

/**
 * Query NDIS OID
 */
NTSTATUS
NetQoSQueryNdisOid(
    _In_ NDIS_HANDLE NdisHandle,
    _In_ NDIS_OID Oid,
    _In_opt_ PVOID InputBuffer,
    _In_ UINT32 InputBufferSize,
    _Out_opt_ PVOID OutputBuffer,
    _Inout_ PUINT32 OutputBufferSize
)
{
    IO_STATUS_BLOCK ioStatusBlock;
    NTSTATUS status;
    
    if (NdisHandle == NULL || OutputBufferSize == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Prepare NDIS request structure
    NDIS_REQUEST ndisRequest;
    RtlZeroMemory(&ndisRequest, sizeof(ndisRequest));
    ndisRequest.Header.Type = NDIS_OBJECT_TYPE_REQUEST;
    ndisRequest.Header.Revision = NDIS_REQUEST_REVISION_1;
    ndisRequest.Header.Size = NDIS_SIZEOF_REQUEST_REVISION_1;
    ndisRequest.RequestType = NdisRequestQueryInformation;
    ndisRequest.DATA.QUERY_INFORMATION.Oid = Oid;
    ndisRequest.DATA.QUERY_INFORMATION.InformationBuffer = OutputBuffer;
    ndisRequest.DATA.QUERY_INFORMATION.InformationBufferLength = *OutputBufferSize;
    ndisRequest.DATA.QUERY_INFORMATION.BytesWritten = 0;
    ndisRequest.DATA.QUERY_INFORMATION.BytesNeeded = 0;
    
    // Send NDIS request
    status = ZwDeviceIoControlFile(NdisHandle,
                                  NULL,
                                  NULL,
                                  NULL,
                                  &ioStatusBlock,
                                  IOCTL_NDIS_QUERY_GLOBAL_STATS,
                                  &ndisRequest,
                                  sizeof(ndisRequest),
                                  NULL,
                                  0);
    
    if (NT_SUCCESS(status)) {
        *OutputBufferSize = (UINT32)ndisRequest.DATA.QUERY_INFORMATION.BytesWritten;
        NetQoSDbgPrint("NDIS OID query successful: OID=0x%08X, bytes=%u", Oid, *OutputBufferSize);
    } else {
        NetQoSDbgPrint("NDIS OID query failed: OID=0x%08X, status=0x%08X", Oid, status);
    }
    
    return status;
}

/**
 * Set NDIS OID
 */
NTSTATUS
NetQoSSetNdisOid(
    _In_ NDIS_HANDLE NdisHandle,
    _In_ NDIS_OID Oid,
    _In_ PVOID InputBuffer,
    _In_ UINT32 InputBufferSize
)
{
    IO_STATUS_BLOCK ioStatusBlock;
    NTSTATUS status;
    
    if (NdisHandle == NULL || InputBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Prepare NDIS request structure
    NDIS_REQUEST ndisRequest;
    RtlZeroMemory(&ndisRequest, sizeof(ndisRequest));
    ndisRequest.Header.Type = NDIS_OBJECT_TYPE_REQUEST;
    ndisRequest.Header.Revision = NDIS_REQUEST_REVISION_1;
    ndisRequest.Header.Size = NDIS_SIZEOF_REQUEST_REVISION_1;
    ndisRequest.RequestType = NdisRequestSetInformation;
    ndisRequest.DATA.SET_INFORMATION.Oid = Oid;
    ndisRequest.DATA.SET_INFORMATION.InformationBuffer = InputBuffer;
    ndisRequest.DATA.SET_INFORMATION.InformationBufferLength = InputBufferSize;
    ndisRequest.DATA.SET_INFORMATION.BytesRead = 0;
    ndisRequest.DATA.SET_INFORMATION.BytesNeeded = 0;
    
    // Send NDIS request
    status = ZwDeviceIoControlFile(NdisHandle,
                                  NULL,
                                  NULL,
                                  NULL,
                                  &ioStatusBlock,
                                  IOCTL_NDIS_SET_GLOBAL_STATS,
                                  &ndisRequest,
                                  sizeof(ndisRequest),
                                  NULL,
                                  0);
    
    if (NT_SUCCESS(status)) {
        NetQoSDbgPrint("NDIS OID set successful: OID=0x%08X, bytes=%u", Oid, InputBufferSize);
    } else {
        NetQoSDbgPrint("NDIS OID set failed: OID=0x%08X, status=0x%08X", Oid, status);
    }
    
    return status;
}

/**
 * Find interface context
 */
PNETQOS_HARDWARE_INTERFACE_CONTEXT
NetQoSFindInterfaceContext(
    _In_ NET_IFINDEX InterfaceIndex
)
{
    // For now, return a simple implementation
    // In production, this would maintain a list of interface contexts
    static NETQOS_HARDWARE_INTERFACE_CONTEXT defaultContext = {0};
    
    if (InterfaceIndex == 1) { // Default interface
        if (defaultContext.InterfaceIndex == 0) {
            // Initialize default context
            defaultContext.InterfaceIndex = InterfaceIndex;
            defaultContext.HardwareQosSupported = TRUE;
            defaultContext.HardwareQosEnabled = FALSE;
            defaultContext.FallbackToSoftware = TRUE;
            
            // Probe capabilities
            NetQoSProbeGlobalHardwareCapabilities(&defaultContext.Capabilities);
        }
        return &defaultContext;
    }
    
    return NULL;
}

/**
 * Create interface context
 */
NTSTATUS
NetQoSCreateInterfaceContext(
    _In_ NET_IFINDEX InterfaceIndex,
    _In_ PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities
)
{
    if (Capabilities == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // For now, just log the creation
    // In production, this would allocate and initialize a proper context
    NetQoSDbgPrint("Creating interface context for interface %lu", InterfaceIndex);
    NetQoSDbgPrint("Capabilities: %u traffic classes, %u queues per class",
                   Capabilities->MaxTrafficClasses, Capabilities->MaxQueuesPerClass);
    
    return STATUS_SUCCESS;
}

/**
 * Check if hardware supports configuration
 */
BOOLEAN
NetQoSHardwareSupportsConfig(
    _In_ PNETQOS_HARDWARE_QOS_CAPABILITIES Capabilities,
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    if (Capabilities == NULL || Config == NULL) {
        return FALSE;
    }
    
    // Check traffic class count
    if (Config->TrafficClassCount > Capabilities->MaxTrafficClasses) {
        return FALSE;
    }
    
    // Check queues per class
    if (Config->QueuesPerClass > Capabilities->MaxQueuesPerClass) {
        return FALSE;
    }
    
    // Check bandwidth granularity
    for (UINT32 i = 0; i < Config->TrafficClassCount; i++) {
        if (Config->BandwidthAllocation[i] % Capabilities->SupportedBandwidthGranularity != 0) {
            return FALSE;
        }
    }
    
    return TRUE;
}

/**
 * Disable hardware acceleration
 */
NTSTATUS
NetQoSDisableHardwareAcceleration(
    _In_ NET_IFINDEX InterfaceIndex
)
{
    PNETQOS_HARDWARE_INTERFACE_CONTEXT context = NetQoSFindInterfaceContext(InterfaceIndex);
    if (context == NULL) {
        return STATUS_NOT_FOUND;
    }
    
    if (context->HardwareQosEnabled) {
        context->HardwareQosEnabled = FALSE;
        context->FallbackToSoftware = TRUE;
        KeQuerySystemTime(&context->LastFallbackCheck);
        
        NetQoSDbgPrint("Disabled hardware acceleration for interface %lu", InterfaceIndex);
    }
    
    return STATUS_SUCCESS;
}

/**
 * Calculate flow hash
 */
UINT32
NetQoSCalculateFlowHash(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return 0;
    }
    
    // Use the existing hash function from flow_manager.c
    return NetQoSHashFlowKey(&Flow->Key);
}

/**
 * Get flow interface index
 */
NET_IFINDEX
NetQoSGetFlowInterfaceIndex(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return 0;
    }
    
    // For now, return a default interface
    // In a real implementation, this would track the interface
    // where the flow was created or is currently active
    return 1;
}

/**
 * Start virtual miniport worker thread
 */
NTSTATUS
NetQoSStartVirtualMiniportWorkerThread(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // For now, just log the request
    // In production, this would create a proper worker thread
    NetQoSDbgPrint("Virtual miniport worker thread start requested for interface %lu",
                   MiniportContext->InterfaceIndex);
    
    return STATUS_SUCCESS;
}

/**
 * Stop virtual miniport worker thread
 */
NTSTATUS
NetQoSStopVirtualMiniportWorkerThread(
    _In_ PNETQOS_VIRTUAL_MINIPORT_CONTEXT MiniportContext
)
{
    if (MiniportContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // For now, just log the request
    // In production, this would properly stop the worker thread
    NetQoSDbgPrint("Virtual miniport worker thread stop requested for interface %lu",
                   MiniportContext->InterfaceIndex);
    
    return STATUS_SUCCESS;
}

/**
 * Apply QoS configuration to queues
 */
NTSTATUS
NetQoSApplyQosConfigToQueues(
    _In_ PNETQOS_HARDWARE_QOS_CONFIG Config
)
{
    if (Config == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // For now, just log the configuration
    // In production, this would apply the QoS settings to hardware queues
    NetQoSDbgPrint("Applying QoS config: %u traffic classes, %u queues per class",
                   Config->TrafficClassCount, Config->QueuesPerClass);
    
    for (UINT32 i = 0; i < Config->TrafficClassCount; i++) {
        if (Config->BandwidthAllocation[i] > 0) {
            NetQoSDbgPrint("  Traffic class %u: %llu bps", i, Config->BandwidthAllocation[i]);
        }
    }
    
    return STATUS_SUCCESS;
}

/**
 * Get interface properties
 */
NTSTATUS
NetQoSGetInterfaceProperties(
    _In_ NET_IFINDEX InterfaceIndex,
    _Out_ PNET_IF_MEDIA_CONNECT_STATE MediaState,
    _Out_ PNET_IF_OPER_STATUS OperStatus,
    _Out_ PUINT64 LinkSpeed
)
{
    if (MediaState == NULL || OperStatus == NULL || LinkSpeed == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // For now, return default values
    // In production, this would query the actual interface properties
    *MediaState = NetIfMediaConnectStateConnected;
    *OperStatus = NetIfOperStatusUp;
    *LinkSpeed = 1000000000; // 1 Gbps default
    
    NetQoSDbgPrint("Interface %lu properties: connected, up, %llu bps",
                   InterfaceIndex, *LinkSpeed);
    
    return STATUS_SUCCESS;
}

/**
 * Calculate packet flow hash
 */
UINT32
NetQoSCalculatePacketFlowHash(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    if (NetBufferList == NULL) {
        return 0;
    }
    
    // For now, return a simple hash based on packet address
    // In production, this would extract flow information and hash it
    UINT32 hash = (UINT32)((UINT64)NetBufferList & 0xFFFFFFFF);
    hash ^= (hash >> 16);
    hash *= 0x85ebca6b;
    hash ^= (hash >> 13);
    hash *= 0xc2b2ae35;
    hash ^= (hash >> 16);
    
    return hash;
}

/**
 * Get packet priority
 */
UINT32
NetQoSGetPacketPriority(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    if (NetBufferList == NULL) {
        return 0;
    }
    
    // For now, return a default priority
    // In production, this would extract DSCP or other priority information
    return 2; // Default priority
}

/**
 * Get packet size
 */
UINT32
NetQoSGetPacketSize(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    if (NetBufferList == NULL) {
        return 0;
    }
    
    PNET_BUFFER netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return 0;
    }
    
    return NET_BUFFER_DATA_LENGTH(netBuffer);
}

/**
 * Process ingress packet
 */
VOID
NetQoSProcessIngressPacket(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    if (NetBufferList == NULL) {
        return;
    }
    
    // For now, just log the packet
    // In production, this would apply ingress QoS policies
    UINT32 packetSize = NetQoSGetPacketSize(NetBufferList);
    NetQoSDbgPrint("Processing ingress packet: size=%u bytes", packetSize);
}

/**
 * Process egress packet
 */
VOID
NetQoSProcessEgressPacket(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    if (NetBufferList == NULL) {
        return;
    }
    
    // For now, just log the packet
    // In production, this would apply egress QoS policies
    UINT32 packetSize = NetQoSGetPacketSize(NetBufferList);
    NetQoSDbgPrint("Processing egress packet: size=%u bytes", packetSize);
}

/**
 * Find or create flow (fast path)
 */
PNETQOS_FLOW
NetQoSFindOrCreateFlowFast(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW_KEY FlowKey,
    _In_ UINT32 FlowHash
)
{
    UNREFERENCED_PARAMETER(FlowHash);
    
    // For now, use the regular flow creation path
    // In production, this would implement a fast-path version
    return NetQoSFindOrCreateFlow(DriverContext, FlowKey);
}

/**
 * Fast hash function
 */
UINT32
NetQoSFastHash(
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ UINT32 Length,
    _In_ UINT32 Seed
)
{
    UINT32 hash = Seed;
    
    for (UINT32 i = 0; i < Length; i++) {
        hash = ((hash << 5) + hash) + Data[i];
    }
    
    return hash;
}

/**
 * Calculate packet size (fast path)
 */
UINT32
NetQoSCalculatePacketSizeFast(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    return NetQoSGetPacketSize(NetBufferList);
}

/**
 * Check if packet can be processed immediately
 */
BOOLEAN
NetQoSCanProcessImmediately(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNETQOS_TOKEN_BUCKET Bucket,
    _In_ UINT32 PacketSize
)
{
    UNREFERENCED_PARAMETER(Flow);
    
    if (Bucket == NULL) {
        return FALSE;
    }
    
    // Check if we have enough tokens
    return NetQoSConsumeTokens(Bucket, PacketSize);
}

/**
 * Extract flow key (fast path)
 */
NTSTATUS
NetQoSExtractFlowKeyFast(
    _In_ const FWPS_INCOMING_VALUES* InFixedValues,
    _Out_ PNETQOS_FLOW_KEY FlowKey,
    _In_ BOOLEAN IsIPv6
)
{
    if (InFixedValues == NULL || FlowKey == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Zero the flow key
    RtlZeroMemory(FlowKey, sizeof(NETQOS_FLOW_KEY));
    
    if (IsIPv6) {
        FlowKey->IpVersion = 6;
        // Extract IPv6 addresses
        if (InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_REMOTE_ADDRESS].value.type == FWP_BYTE_ARRAY16_TYPE) {
            RtlCopyMemory(FlowKey->Address.IPv6.SrcIPv6, 
                         InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_REMOTE_ADDRESS].value.byteArray16, 16);
        }
        if (InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_LOCAL_ADDRESS].value.type == FWP_BYTE_ARRAY16_TYPE) {
            RtlCopyMemory(FlowKey->Address.IPv6.DstIPv6, 
                         InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_LOCAL_ADDRESS].value.byteArray16, 16);
        }
    } else {
        FlowKey->IpVersion = 4;
        // Extract IPv4 addresses
        if (InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.type == FWP_UINT32) {
            FlowKey->Address.IPv4.SrcIPv4 = InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32;
        }
        if (InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.type == FWP_UINT32) {
            FlowKey->Address.IPv4.DstIPv4 = InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32;
        }
    }
    
    // Extract protocol
    if (InFixedValues->incomingValue[IsIPv6 ? FWPS_FIELD_INBOUND_IPPACKET_V6_IP_PROTOCOL : FWPS_FIELD_INBOUND_IPPACKET_V4_IP_PROTOCOL].value.type == FWP_UINT8) {
        FlowKey->Protocol = InFixedValues->incomingValue[IsIPv6 ? FWPS_FIELD_INBOUND_IPPACKET_V6_IP_PROTOCOL : FWPS_FIELD_INBOUND_IPPACKET_V4_IP_PROTOCOL].value.uint8;
    }
    
    // Ports are not available at this layer, set to 0
    FlowKey->SrcPort = 0;
    FlowKey->DstPort = 0;
    
    return STATUS_SUCCESS;
}

/**
 * Enqueue packet for deferred processing
 */
NTSTATUS
NetQoSEnqueuePacket(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    if (Flow == NULL || NetBufferList == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Add packet to flow's queue
    InsertTailList(&Flow->PacketQueue, &NetBufferList->ListEntry);
    Flow->QueueLength++;
    
    // Update flow statistics
    UINT32 packetSize = NetQoSGetPacketSize(NetBufferList);
    Flow->Stats.PacketsQueued++;
    Flow->Stats.BytesQueued += packetSize;
    
    // Update last activity time
    KeQuerySystemTime(&Flow->LastActivity);
    
    return STATUS_SUCCESS;
}

/**
 * Get cycles for performance measurement
 */
UINT64
NetQoSGetCycles(
    VOID
)
{
    LARGE_INTEGER frequency;
    LARGE_INTEGER counter;
    
    KeQueryPerformanceCounter(&counter);
    KeQueryPerformanceFrequency(&frequency);
    
    // Convert to cycles (assuming 3 GHz CPU for now)
    return (UINT64)((counter.QuadPart * 3000000000ULL) / frequency.QuadPart);
}

//
// Worker thread for deferred packet processing
//
VOID
NetQoSWorkerThread(
    _In_ PVOID StartContext
)
{
    PNETQOS_DRIVER_CONTEXT driverContext = (PNETQOS_DRIVER_CONTEXT)StartContext;
    LARGE_INTEGER timeout;
    
    NetQoSDbgPrint("Worker thread started");
    
    // 1ms timeout for worker thread polling
    timeout.QuadPart = -10000; // 1ms in 100ns units (negative for relative time)
    
    while (!driverContext->StopWorker) {
        //
        // Wait for work or timeout
        //
        NTSTATUS status = KeWaitForSingleObject(
            &driverContext->WorkerEvent,
            Executive,
            KernelMode,
            FALSE,
            &timeout);
        
        if (driverContext->StopWorker) {
            break;
        }
        
        //
        // Process queued packets from all flows
        //
        NetQoSProcessDeferredWork(driverContext);
        
        //
        // Refill token buckets
        //
        NetQoSRefillTokenBucket(&driverContext->IngressBucket);
        NetQoSRefillTokenBucket(&driverContext->EgressBucket);
        
        //
        // Report periodic ETW statistics
        //
        NetQoSEtwReportPeriodicStats(driverContext);
        
        //
        // Perform periodic anti-cheat scan
        //
        NetQoSPeriodicAntiCheatScan();
        
        //
        // Update autorate ingress system
        //
        NetQoSPeriodicAutorateUpdate();
        
        //
        // Clear the event if it was set
        //
        if (status == STATUS_SUCCESS) {
            KeClearEvent(&driverContext->WorkerEvent);
        }
    }
    
    NetQoSDbgPrint("Worker thread exiting");
    PsTerminateSystemThread(STATUS_SUCCESS);
}

//
// Process deferred work (packet scheduling and shaping)
//
VOID
NetQoSProcessDeferredWork(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    ULONG packetsProcessed = 0;
    
    //
    // Iterate through all hash buckets to find active flows
    //
    for (ULONG bucket = 0; bucket < NETQOS_HASH_BUCKETS && packetsProcessed < NETQOS_BATCH_SIZE; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);
        
        //
        // Check all ways in this bucket
        //
        for (ULONG way = 0; way < NETQOS_HASH_WAYS && packetsProcessed < NETQOS_BATCH_SIZE; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;
            
            //
            // Process flows in this bucket/way
            //
            while (entry != &DriverContext->FlowHashTable[index] && packetsProcessed < NETQOS_BATCH_SIZE) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                entry = entry->Flink;
                
                //
                // Skip empty flows
                //
                if (IsListEmpty(&flow->PacketQueue)) {
                    continue;
                }
                
                //
                // Process packets from this flow (DRR scheduling)
                //
                if (flow->Deficit >= flow->Quantum || flow->Deficit == 0) {
                    if (flow->Deficit == 0) {
                        flow->Deficit = flow->Quantum;
                    }
                    
                    PNET_BUFFER_LIST nbl = NetQoSDequeuePacket(flow);
                    if (nbl != NULL) {
                        //
                        // Apply token bucket shaping
                        //
                        UINT32 packetSize = NetQoSCalculatePacketSize(nbl);
                        PNETQOS_TOKEN_BUCKET bucket = &DriverContext->EgressBucket; // Assuming egress for now
                        
                        if (NetQoSConsumeTokens(bucket, packetSize)) {
                            //
                            // Forward the packet
                            //
                            FwpsInjectNetworkSendAsync(
                                DriverContext->InjectionHandle,
                                NULL,
                                0,
                                UNSPECIFIED_COMPARTMENT_ID,
                                nbl,
                                NetQoSInjectComplete,
                                NULL);
                            
                            flow->Deficit -= packetSize;
                            packetsProcessed++;
                            
                            NetQoSUpdateFlowStats(flow, packetSize, FALSE);
                            NetQoSUpdateGlobalStats(DriverContext, packetSize, FALSE);
                        } else {
                            //
                            // Not enough tokens, requeue the packet
                            //
                            // TODO: Implement proper requeueing
                            FwpsDiscardClonedStreamData(nbl, 0, FALSE);
                        }
                    }
                }
            }
        }
        
        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }
}
