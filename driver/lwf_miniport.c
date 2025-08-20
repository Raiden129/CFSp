//
// NetQoS Driver - NDIS LWF (Lightweight Filter) Implementation  
// High-performance fast path for packet queuing and shaping
// WFP is used only for flow discovery/classification, LWF handles the data plane
//

#include "netqos_common.h"
#include <ndis.h>

//
// LWF Constants
//
#define NETQOS_LWF_TAG                  'fwlN'
#define NETQOS_LWF_FRIENDLY_NAME        L"NetQoS Lightweight Filter"
#define NETQOS_LWF_UNIQUE_NAME          L"{B85C4A5F-5C5D-4F4A-8E5F-1A2B3C4D5E6F}"
#define NETQOS_LWF_SERVICE_NAME         L"NetQoSLWF"

//
// LWF Module Context
//
typedef struct _NETQOS_LWF_MODULE_CONTEXT {
    LIST_ENTRY ListEntry;           // For global module list
    NDIS_HANDLE FilterModuleContext;
    NDIS_HANDLE FilterHandle;
    NDIS_STRING FilterFriendlyName;
    NDIS_STRING FilterUniqueName;
    
    // Interface information
    NET_IFINDEX InterfaceIndex;
    NET_LUID InterfaceLuid;
    IF_TYPE InterfaceType;
    ULONG LinkSpeed;
    NDIS_MEDIUM MediaType;
    BOOLEAN IsWireless;
    
    // Fast path processing
    BOOLEAN FastPathEnabled;
    BOOLEAN CompatibilityMode;
    
    // Per-interface statistics
    NETQOS_INTERFACE_STATS InterfaceStats;
    
    // Anti-cheat detection
    BOOLEAN AntiCheatDetected;
    
    // Offload capabilities
    NDIS_OFFLOAD_PARAMETERS OffloadParameters;
    BOOLEAN TsoEnabled;
    BOOLEAN RscEnabled;
    BOOLEAN ChecksumOffloadEnabled;
    
} NETQOS_LWF_MODULE_CONTEXT, *PNETQOS_LWF_MODULE_CONTEXT;

//
// Interface statistics
//
typedef struct _NETQOS_INTERFACE_STATS {
    UINT64 PacketsProcessed;
    UINT64 PacketsQueued;
    UINT64 PacketsDropped;
    UINT64 BytesProcessed;
    UINT64 FastPathHits;
    UINT64 SlowPathHits;
    UINT64 TsoPackets;
    UINT64 RscPackets;
    LARGE_INTEGER LastUpdate;
} NETQOS_INTERFACE_STATS, *PNETQOS_INTERFACE_STATS;

//
// Global LWF state
//
typedef struct _NETQOS_LWF_GLOBAL_DATA {
    NDIS_HANDLE FilterDriverHandle;
    NDIS_HANDLE FilterDriverContext;
    LIST_ENTRY ModuleList;
    NDIS_SPIN_LOCK ModuleListLock;
    BOOLEAN AntiCheatCompatMode;
    PNETQOS_DRIVER_CONTEXT DriverContext;
} NETQOS_LWF_GLOBAL_DATA, *PNETQOS_LWF_GLOBAL_DATA;

//
// Global variables
//
NETQOS_LWF_GLOBAL_DATA g_LwfGlobalData = {0};

//
// Function prototypes
//
DRIVER_INITIALIZE DriverEntry;

// LWF Handler functions
FILTER_ATTACH NetQoSLwfAttach;
FILTER_DETACH NetQoSLwfDetach;
FILTER_RESTART NetQoSLwfRestart;
FILTER_PAUSE NetQoSLwfPause;
FILTER_SET_OPTIONS NetQoSLwfSetOptions;
FILTER_OID_REQUEST NetQoSLwfOidRequest;
FILTER_OID_REQUEST_COMPLETE NetQoSLwfOidRequestComplete;
FILTER_STATUS NetQoSLwfStatus;
FILTER_NET_PNP_EVENT NetQoSLwfNetPnpEvent;

// Send/Receive handlers  
FILTER_SEND_NET_BUFFER_LISTS NetQoSLwfSendNetBufferLists;
FILTER_SEND_NET_BUFFER_LISTS_COMPLETE NetQoSLwfSendNetBufferListsComplete;
FILTER_RECEIVE_NET_BUFFER_LISTS NetQoSLwfReceiveNetBufferLists;
FILTER_RETURN_NET_BUFFER_LISTS NetQoSLwfReturnNetBufferLists;

// Internal functions
NTSTATUS NetQoSLwfProcessSendPackets(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG SendFlags
);

NTSTATUS NetQoSLwfProcessReceivePackets(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReceiveFlags
);

BOOLEAN NetQoSLwfDetectAntiCheat(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext
);

VOID NetQoSLwfEnableCompatibilityMode(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext
);

BOOLEAN NetQoSLwfIsVpnInterface(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext
);

//
// Register LWF with NDIS
//
NTSTATUS
NetQoSRegisterLwf(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NTSTATUS status;
    NDIS_FILTER_DRIVER_CHARACTERISTICS filterCharacteristics;
    NDIS_STRING friendlyName = RTL_CONSTANT_STRING(NETQOS_LWF_FRIENDLY_NAME);
    NDIS_STRING uniqueName = RTL_CONSTANT_STRING(NETQOS_LWF_UNIQUE_NAME);
    NDIS_STRING serviceName = RTL_CONSTANT_STRING(NETQOS_LWF_SERVICE_NAME);

    NetQoSDbgPrint("Registering NetQoS LWF");

    //
    // Initialize global data
    //
    RtlZeroMemory(&g_LwfGlobalData, sizeof(g_LwfGlobalData));
    InitializeListHead(&g_LwfGlobalData.ModuleList);
    NdisAllocateSpinLock(&g_LwfGlobalData.ModuleListLock);
    g_LwfGlobalData.DriverContext = DriverContext;

    //
    // Initialize filter characteristics
    //
    RtlZeroMemory(&filterCharacteristics, sizeof(filterCharacteristics));
    
    filterCharacteristics.Header.Type = NDIS_OBJECT_TYPE_FILTER_DRIVER_CHARACTERISTICS;
    filterCharacteristics.Header.Size = sizeof(NDIS_FILTER_DRIVER_CHARACTERISTICS);
    filterCharacteristics.Header.Revision = NDIS_FILTER_CHARACTERISTICS_REVISION_3;

    filterCharacteristics.MajorNdisVersion = NDIS_FILTER_MAJOR_VERSION;
    filterCharacteristics.MinorNdisVersion = NDIS_FILTER_MINOR_VERSION;
    filterCharacteristics.MajorDriverVersion = 1;
    filterCharacteristics.MinorDriverVersion = 0;
    filterCharacteristics.Flags = 0;

    filterCharacteristics.FriendlyName = friendlyName;
    filterCharacteristics.UniqueName = uniqueName;
    filterCharacteristics.ServiceName = serviceName;

    //
    // Set handler functions
    //
    filterCharacteristics.SetOptionsHandler = NetQoSLwfSetOptions;
    filterCharacteristics.AttachHandler = NetQoSLwfAttach;
    filterCharacteristics.DetachHandler = NetQoSLwfDetach;
    filterCharacteristics.RestartHandler = NetQoSLwfRestart;
    filterCharacteristics.PauseHandler = NetQoSLwfPause;
    filterCharacteristics.SetFilterModuleOptionsHandler = NULL;
    filterCharacteristics.OidRequestHandler = NetQoSLwfOidRequest;
    filterCharacteristics.OidRequestCompleteHandler = NetQoSLwfOidRequestComplete;
    filterCharacteristics.CancelOidRequestHandler = NULL;
    filterCharacteristics.SendNetBufferListsHandler = NetQoSLwfSendNetBufferLists;
    filterCharacteristics.SendNetBufferListsCompleteHandler = NetQoSLwfSendNetBufferListsComplete;
    filterCharacteristics.ReceiveNetBufferListsHandler = NetQoSLwfReceiveNetBufferLists;
    filterCharacteristics.ReturnNetBufferListsHandler = NetQoSLwfReturnNetBufferLists;
    filterCharacteristics.StatusHandler = NetQoSLwfStatus;
    filterCharacteristics.NetPnpEventHandler = NetQoSLwfNetPnpEvent;

    //
    // Register the filter
    //
    status = NdisFRegisterFilterDriver(
        DriverContext->WdfDriverObject,
        (NDIS_HANDLE)DriverContext,
        &filterCharacteristics,
        &g_LwfGlobalData.FilterDriverHandle);

    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("NdisFRegisterFilterDriver failed: 0x%08X", status);
        NdisFreeSpinLock(&g_LwfGlobalData.ModuleListLock);
        return status;
    }

    NetQoSDbgPrint("NetQoS LWF registered successfully");
    return STATUS_SUCCESS;
}

//
// Unregister LWF
//
VOID
NetQoSUnregisterLwf(
    VOID
)
{
    NetQoSDbgPrint("Unregistering NetQoS LWF");

    if (g_LwfGlobalData.FilterDriverHandle != NULL) {
        NdisFDeregisterFilterDriver(g_LwfGlobalData.FilterDriverHandle);
        g_LwfGlobalData.FilterDriverHandle = NULL;
    }

    NdisFreeSpinLock(&g_LwfGlobalData.ModuleListLock);
    NetQoSDbgPrint("NetQoS LWF unregistered");
}

//
// LWF Attach Handler
//
NDIS_STATUS
NetQoSLwfAttach(
    _In_ NDIS_HANDLE NdisFilterHandle,
    _In_ NDIS_HANDLE FilterDriverContext,
    _In_ PNDIS_FILTER_ATTACH_PARAMETERS AttachParameters
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext;
    NDIS_STATUS status = NDIS_STATUS_SUCCESS;
    NDIS_FILTER_ATTRIBUTES filterAttributes;

    UNREFERENCED_PARAMETER(FilterDriverContext);

    NetQoSDbgPrint("LWF Attach: Interface %ws", AttachParameters->BaseMiniportName->Buffer);

    //
    // Allocate module context
    //
    moduleContext = NdisAllocateMemoryWithTagPriority(
        NdisFilterHandle,
        sizeof(NETQOS_LWF_MODULE_CONTEXT),
        NETQOS_LWF_TAG,
        NormalPoolPriority);

    if (moduleContext == NULL) {
        NetQoSDbgPrint("Failed to allocate module context");
        return NDIS_STATUS_RESOURCES;
    }

    RtlZeroMemory(moduleContext, sizeof(NETQOS_LWF_MODULE_CONTEXT));
    moduleContext->FilterHandle = NdisFilterHandle;

    //
    // Copy interface information
    //
    moduleContext->InterfaceIndex = AttachParameters->BaseMiniportIfIndex;
    moduleContext->InterfaceLuid = AttachParameters->BaseMiniportNetLuid;
    moduleContext->MediaType = AttachParameters->BaseMiniportMediaType;
    
    //
    // Check for special interface types that require compatibility mode
    //
    if (NetQoSLwfIsVpnInterface(moduleContext) || 
        NetQoSLwfDetectAntiCheat(moduleContext)) {
        
        NetQoSDbgPrint("Enabling compatibility mode for interface");
        NetQoSLwfEnableCompatibilityMode(moduleContext);
    } else {
        moduleContext->FastPathEnabled = TRUE;
        moduleContext->CompatibilityMode = FALSE;
    }

    //
    // Set filter attributes
    //
    RtlZeroMemory(&filterAttributes, sizeof(filterAttributes));
    filterAttributes.Header.Type = NDIS_OBJECT_TYPE_FILTER_ATTRIBUTES;
    filterAttributes.Header.Size = sizeof(NDIS_FILTER_ATTRIBUTES);
    filterAttributes.Header.Revision = NDIS_FILTER_ATTRIBUTES_REVISION_1;
    filterAttributes.Flags = 0;

    status = NdisFSetAttributes(NdisFilterHandle, moduleContext, &filterAttributes);
    if (status != NDIS_STATUS_SUCCESS) {
        NetQoSDbgPrint("NdisFSetAttributes failed: 0x%08X", status);
        NdisFreeMemory(moduleContext, 0, 0);
        return status;
    }

    //
    // Add to global module list
    //
    NdisAcquireSpinLock(&g_LwfGlobalData.ModuleListLock);
    InsertTailList(&g_LwfGlobalData.ModuleList, &moduleContext->ListEntry);
    NdisReleaseSpinLock(&g_LwfGlobalData.ModuleListLock);

    KeQuerySystemTime(&moduleContext->InterfaceStats.LastUpdate);

    NetQoSDbgPrint("LWF Attach completed successfully");
    return NDIS_STATUS_SUCCESS;
}

//
// LWF Detach Handler
//
NDIS_STATUS
NetQoSLwfDetach(
    _In_ NDIS_HANDLE FilterModuleContext
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    NetQoSDbgPrint("LWF Detach");

    if (moduleContext != NULL) {
        //
        // Remove from global list
        //
        NdisAcquireSpinLock(&g_LwfGlobalData.ModuleListLock);
        RemoveEntryList(&moduleContext->ListEntry);
        NdisReleaseSpinLock(&g_LwfGlobalData.ModuleListLock);

        //
        // Free module context
        //
        NdisFreeMemory(moduleContext, 0, 0);
    }

    NetQoSDbgPrint("LWF Detach completed");
    return NDIS_STATUS_SUCCESS;
}

//
// LWF Restart Handler
//
NDIS_STATUS
NetQoSLwfRestart(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNDIS_FILTER_RESTART_PARAMETERS RestartParameters
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    UNREFERENCED_PARAMETER(RestartParameters);

    NetQoSDbgPrint("LWF Restart");

    if (moduleContext != NULL) {
        //
        // Re-enable fast path if not in compatibility mode
        //
        if (!moduleContext->CompatibilityMode) {
            moduleContext->FastPathEnabled = TRUE;
        }
    }

    NetQoSDbgPrint("LWF Restart completed");
    return NDIS_STATUS_SUCCESS;
}

//
// LWF Pause Handler
//
NDIS_STATUS
NetQoSLwfPause(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNDIS_FILTER_PAUSE_PARAMETERS PauseParameters
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    UNREFERENCED_PARAMETER(PauseParameters);

    NetQoSDbgPrint("LWF Pause");

    if (moduleContext != NULL) {
        moduleContext->FastPathEnabled = FALSE;
    }

    NetQoSDbgPrint("LWF Pause completed");
    return NDIS_STATUS_SUCCESS;
}

//
// LWF Set Options Handler
//
NDIS_STATUS
NetQoSLwfSetOptions(
    _In_ NDIS_HANDLE NdisFilterHandle,
    _In_ NDIS_HANDLE FilterDriverContext
)
{
    UNREFERENCED_PARAMETER(NdisFilterHandle);
    UNREFERENCED_PARAMETER(FilterDriverContext);

    return NDIS_STATUS_SUCCESS;
}

//
// Send Net Buffer Lists - Fast Path Processing
//
VOID
NetQoSLwfSendNetBufferLists(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG SendFlags
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PortNumber);

    //
    // Fast path: process packets directly in LWF without going through WFP
    //
    if (moduleContext->FastPathEnabled && !moduleContext->CompatibilityMode) {
        
        status = NetQoSLwfProcessSendPackets(moduleContext, NetBufferLists, SendFlags);
        
        if (NT_SUCCESS(status)) {
            moduleContext->InterfaceStats.FastPathHits++;
            
            //
            // Forward processed packets
            //
            NdisFSendNetBufferLists(
                moduleContext->FilterHandle,
                NetBufferLists,
                PortNumber,
                SendFlags);
            return;
        } else {
            //
            // Fall back to slow path (WFP processing)
            //
            moduleContext->InterfaceStats.SlowPathHits++;
        }
    }

    //
    // Compatibility mode or fast path failed - pass through to WFP
    //
    NdisFSendNetBufferLists(
        moduleContext->FilterHandle,
        NetBufferLists,
        PortNumber,
        SendFlags);
}

//
// Send Complete Handler
//
VOID
NetQoSLwfSendNetBufferListsComplete(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG SendCompleteFlags
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    UNREFERENCED_PARAMETER(moduleContext);

    //
    // Simply pass the completion up
    //
    NdisFSendNetBufferListsComplete(
        moduleContext->FilterHandle,
        NetBufferLists,
        SendCompleteFlags);
}

//
// Receive Net Buffer Lists - Fast Path Processing
//
VOID
NetQoSLwfReceiveNetBufferLists(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ NDIS_PORT_NUMBER PortNumber,
    _In_ ULONG NumberOfNetBufferLists,
    _In_ ULONG ReceiveFlags
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PortNumber);
    UNREFERENCED_PARAMETER(NumberOfNetBufferLists);

    //
    // Fast path: process ingress packets directly in LWF
    //
    if (moduleContext->FastPathEnabled && !moduleContext->CompatibilityMode) {
        
        status = NetQoSLwfProcessReceivePackets(moduleContext, NetBufferLists, ReceiveFlags);
        
        if (NT_SUCCESS(status)) {
            moduleContext->InterfaceStats.FastPathHits++;
            
            //
            // Forward processed packets up the stack
            //
            NdisFIndicateReceiveNetBufferLists(
                moduleContext->FilterHandle,
                NetBufferLists,
                PortNumber,
                NumberOfNetBufferLists,
                ReceiveFlags);
            return;
        } else {
            //
            // Fall back to slow path
            //
            moduleContext->InterfaceStats.SlowPathHits++;
        }
    }

    //
    // Pass through to upper layers (WFP will handle)
    //
    NdisFIndicateReceiveNetBufferLists(
        moduleContext->FilterHandle,
        NetBufferLists,
        PortNumber,
        NumberOfNetBufferLists,
        ReceiveFlags);
}

//
// Return Net Buffer Lists Handler
//
VOID
NetQoSLwfReturnNetBufferLists(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReturnFlags
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    //
    // Simply pass the return down
    //
    NdisFReturnNetBufferLists(
        moduleContext->FilterHandle,
        NetBufferLists,
        ReturnFlags);
}

//
// OID Request Handler
//
NDIS_STATUS
NetQoSLwfOidRequest(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNDIS_OID_REQUEST OidRequest
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    //
    // Pass through most OID requests, but intercept offload-related ones
    //
    switch (OidRequest->DATA.SET_INFORMATION.Oid) {
    case OID_TCP_OFFLOAD_PARAMETERS:
        //
        // Store offload parameters for our processing
        //
        if (OidRequest->DATA.SET_INFORMATION.InformationBufferLength >= sizeof(NDIS_OFFLOAD_PARAMETERS)) {
            RtlCopyMemory(
                &moduleContext->OffloadParameters,
                OidRequest->DATA.SET_INFORMATION.InformationBuffer,
                sizeof(NDIS_OFFLOAD_PARAMETERS));
                
            NetQoSDbgPrint("Updated offload parameters");
        }
        break;

    default:
        break;
    }

    //
    // Forward the request
    //
    return NdisFOidRequest(moduleContext->FilterHandle, OidRequest);
}

//
// OID Request Complete Handler
//
VOID
NetQoSLwfOidRequestComplete(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNDIS_OID_REQUEST OidRequest,
    _In_ NDIS_STATUS Status
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    UNREFERENCED_PARAMETER(moduleContext);

    //
    // Simply complete the request
    //
    NdisFOidRequestComplete(moduleContext->FilterHandle, OidRequest, Status);
}

//
// Status Handler
//
VOID
NetQoSLwfStatus(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNDIS_STATUS_INDICATION StatusIndication
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    //
    // Monitor for link status changes
    //
    if (StatusIndication->StatusCode == NDIS_STATUS_LINK_STATE) {
        PNDIS_LINK_STATE linkState = (PNDIS_LINK_STATE)StatusIndication->StatusBuffer;
        if (linkState != NULL) {
            moduleContext->LinkSpeed = linkState->XmitLinkSpeed;
            NetQoSDbgPrint("Link speed updated: %lu bps", moduleContext->LinkSpeed);
        }
    }

    //
    // Forward the status indication
    //
    NdisFIndicateStatus(moduleContext->FilterHandle, StatusIndication);
}

//
// Net PnP Event Handler
//
NDIS_STATUS
NetQoSLwfNetPnpEvent(
    _In_ NDIS_HANDLE FilterModuleContext,
    _In_ PNET_PNP_EVENT_NOTIFICATION NetPnPEventNotification
)
{
    PNETQOS_LWF_MODULE_CONTEXT moduleContext = (PNETQOS_LWF_MODULE_CONTEXT)FilterModuleContext;

    UNREFERENCED_PARAMETER(moduleContext);

    //
    // Forward the PnP event
    //
    return NdisFNetPnPEvent(moduleContext->FilterHandle, NetPnPEventNotification);
}

//
// Process send packets in fast path
//
NTSTATUS
NetQoSLwfProcessSendPackets(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG SendFlags
)
{
    PNET_BUFFER_LIST currentNbl = NetBufferLists;
    PNETQOS_DRIVER_CONTEXT driverContext = g_LwfGlobalData.DriverContext;
    UINT32 packetsProcessed = 0;

    UNREFERENCED_PARAMETER(SendFlags);

    if (driverContext == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    //
    // Process each NET_BUFFER_LIST
    //
    while (currentNbl != NULL && packetsProcessed < NETQOS_BATCH_SIZE) {
        NETQOS_FLOW_KEY flowKey;
        PNETQOS_FLOW flow;
        UINT32 packetSize;
        BOOLEAN canProcessFast = TRUE;

        //
        // Extract flow information from packet headers
        //
        NTSTATUS status = NetQoSLwfExtractFlowFromNbl(currentNbl, &flowKey);
        if (!NT_SUCCESS(status)) {
            // Can't parse packet, fall back to WFP
            return status;
        }

        //
        // Find or create flow
        //
        flow = NetQoSFindOrCreateFlow(driverContext, &flowKey);
        if (flow == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        packetSize = NetQoSCalculatePacketSize(currentNbl);

        //
        // Check if we can process immediately (fast path conditions)
        //
        if (IsListEmpty(&flow->PacketQueue) && 
            NetQoSConsumeTokens(&driverContext->EgressBucket, packetSize)) {
            
            //
            // Fast path: packet can be processed immediately
            //
            ModuleContext->InterfaceStats.PacketsProcessed++;
            ModuleContext->InterfaceStats.BytesProcessed += packetSize;
            
            NetQoSUpdateFlowStats(flow, packetSize, FALSE);
            NetQoSReleaseFlow(flow);
        } else {
            //
            // Need to queue packet - this requires slower processing
            //
            NetQoSReleaseFlow(flow);
            return STATUS_PENDING; // Fall back to WFP
        }

        currentNbl = NET_BUFFER_LIST_NEXT_NBL(currentNbl);
        packetsProcessed++;
    }

    return STATUS_SUCCESS;
}

//
// Process receive packets in fast path
//
NTSTATUS
NetQoSLwfProcessReceivePackets(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext,
    _In_ PNET_BUFFER_LIST NetBufferLists,
    _In_ ULONG ReceiveFlags
)
{
    PNET_BUFFER_LIST currentNbl = NetBufferLists;
    PNETQOS_DRIVER_CONTEXT driverContext = g_LwfGlobalData.DriverContext;
    UINT32 packetsProcessed = 0;

    UNREFERENCED_PARAMETER(ReceiveFlags);

    if (driverContext == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    //
    // Process ingress packets - simpler than egress since we mainly apply shaping
    //
    while (currentNbl != NULL && packetsProcessed < NETQOS_BATCH_SIZE) {
        UINT32 packetSize = NetQoSCalculatePacketSize(currentNbl);

        //
        // Apply ingress bandwidth control
        //
        if (NetQoSConsumeTokens(&driverContext->IngressBucket, packetSize)) {
            ModuleContext->InterfaceStats.PacketsProcessed++;
            ModuleContext->InterfaceStats.BytesProcessed += packetSize;
        } else {
            //
            // Ingress shaping: mark with ECN or fall back to WFP for dropping
            //
            if (driverContext->Config.EcnEnabled) {
                NetQoSMarkPacketECN(currentNbl);
            } else {
                return STATUS_PENDING; // Let WFP handle dropping
            }
        }

        currentNbl = NET_BUFFER_LIST_NEXT_NBL(currentNbl);
        packetsProcessed++;
    }

    return STATUS_SUCCESS;
}

//
// Extract flow key from NET_BUFFER_LIST headers
//
NTSTATUS
NetQoSLwfExtractFlowFromNbl(
    _In_ PNET_BUFFER_LIST NetBufferList,
    _Out_ PNETQOS_FLOW_KEY FlowKey
)
{
    PNET_BUFFER netBuffer;
    PUCHAR ethHeader;
    PUCHAR ipHeader;
    UINT16 etherType;
    UINT8 ipVersion;
    UINT8 protocol;
    UINT32 ipHeaderLength;

    RtlZeroMemory(FlowKey, sizeof(NETQOS_FLOW_KEY));

    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Get Ethernet header
    //
    ethHeader = NdisGetDataBuffer(netBuffer, 14, NULL, 1, 0);
    if (ethHeader == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    etherType = RtlUshortByteSwap(*(PUSHORT)(ethHeader + 12));

    //
    // Skip VLAN tags if present
    //
    if (etherType == 0x8100) { // 802.1Q VLAN
        etherType = RtlUshortByteSwap(*(PUSHORT)(ethHeader + 16));
        ipHeader = ethHeader + 18; // Skip VLAN tag
    } else {
        ipHeader = ethHeader + 14;
    }

    //
    // Parse IP header based on ethertype
    //
    if (etherType == 0x0800) { // IPv4
        if (NET_BUFFER_DATA_LENGTH(netBuffer) < (ipHeader - ethHeader) + 20) {
            return STATUS_BUFFER_TOO_SMALL;
        }

        FlowKey->IpVersion = 4;
        FlowKey->Address.IPv4.SrcIPv4 = *(PUINT32)(ipHeader + 12);
        FlowKey->Address.IPv4.DstIPv4 = *(PUINT32)(ipHeader + 16);
        protocol = ipHeader[9];
        ipHeaderLength = (ipHeader[0] & 0x0F) * 4;

    } else if (etherType == 0x86DD) { // IPv6
        if (NET_BUFFER_DATA_LENGTH(netBuffer) < (ipHeader - ethHeader) + 40) {
            return STATUS_BUFFER_TOO_SMALL;
        }

        FlowKey->IpVersion = 6;
        RtlCopyMemory(FlowKey->Address.IPv6.SrcIPv6, ipHeader + 8, 16);
        RtlCopyMemory(FlowKey->Address.IPv6.DstIPv6, ipHeader + 24, 16);
        protocol = ipHeader[6];
        ipHeaderLength = 40;

    } else {
        // Non-IP traffic
        return STATUS_NOT_SUPPORTED;
    }

    FlowKey->Protocol = protocol;

    //
    // Extract ports for TCP/UDP
    //
    if ((protocol == IPPROTO_TCP || protocol == IPPROTO_UDP) &&
        NET_BUFFER_DATA_LENGTH(netBuffer) >= (ipHeader - ethHeader) + ipHeaderLength + 4) {
        
        PUCHAR transportHeader = ipHeader + ipHeaderLength;
        FlowKey->SrcPort = RtlUshortByteSwap(*(PUSHORT)(transportHeader + 0));
        FlowKey->DstPort = RtlUshortByteSwap(*(PUSHORT)(transportHeader + 2));
    }

    return STATUS_SUCCESS;
}

//
// Detect anti-cheat software
//
BOOLEAN
NetQoSLwfDetectAntiCheat(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext
)
{
    //
    // Check for common anti-cheat driver signatures
    // This is a simplified detection - production would use more sophisticated methods
    //
    
    // Check if running under Hyper-V (many anti-cheats detect this)
    if (ModuleContext->InterfaceLuid.Info.IfType == IF_TYPE_ETHERNET_CSMACD) {
        // Check for Hyper-V Virtual Ethernet Adapter
        // Real implementation would check miniport driver name/description
    }

    //
    // TODO: Add detection for:
    // - EasyAntiCheat (EAC)
    // - Riot Vanguard
    // - BattlEye
    // - Steam VAC modules
    //
    
    return FALSE; // No anti-cheat detected for now
}

//
// Enable compatibility mode
//
VOID
NetQoSLwfEnableCompatibilityMode(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext
)
{
    ModuleContext->CompatibilityMode = TRUE;
    ModuleContext->FastPathEnabled = FALSE;
    ModuleContext->AntiCheatDetected = TRUE;
    
    //
    // Set global compatibility mode flag
    //
    g_LwfGlobalData.AntiCheatCompatMode = TRUE;
    
    NetQoSDbgPrint("Enabled compatibility mode for interface %lu", 
                   ModuleContext->InterfaceIndex);
}

//
// Check if interface is a VPN
//
BOOLEAN
NetQoSLwfIsVpnInterface(
    _In_ PNETQOS_LWF_MODULE_CONTEXT ModuleContext
)
{
    //
    // Check interface type for common VPN indicators
    //
    switch (ModuleContext->InterfaceLuid.Info.IfType) {
    case IF_TYPE_TUNNEL:
    case IF_TYPE_PPP:
    case IF_TYPE_L2_VLAN:
        return TRUE;
        
    default:
        break;
    }

    //
    // TODO: Add checks for:
    // - TAP/TUN adapters
    // - WireGuard
    // - OpenVPN adapters
    // - Corporate VPN solutions
    //
    
    return FALSE;
}
