//
// NetQoS Driver - WFP Callout Implementation
// Intercepts INBOUND_IPPACKET_V4/V6 and OUTBOUND_IPPACKET_V4/V6
//

#include "netqos_common.h"

//
// WFP callout GUIDs
//
// {12345678-1234-1234-1234-123456789ABC}
DEFINE_GUID(NETQOS_INBOUND_CALLOUT_V4_GUID,
    0x12345678, 0x1234, 0x1234, 0x12, 0x34, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC);

// {12345678-1234-1234-1234-123456789ABD}
DEFINE_GUID(NETQOS_OUTBOUND_CALLOUT_V4_GUID,
    0x12345678, 0x1234, 0x1234, 0x12, 0x34, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBD);

// {12345678-1234-1234-1234-123456789ABE}
DEFINE_GUID(NETQOS_INBOUND_CALLOUT_V6_GUID,
    0x12345678, 0x1234, 0x1234, 0x12, 0x34, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBE);

// {12345678-1234-1234-1234-123456789ABF}
DEFINE_GUID(NETQOS_OUTBOUND_CALLOUT_V6_GUID,
    0x12345678, 0x1234, 0x1234, 0x12, 0x34, 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBF);

//
// WFP filter GUIDs
//
// {87654321-4321-4321-4321-BA9876543210}
DEFINE_GUID(NETQOS_INBOUND_FILTER_V4_GUID,
    0x87654321, 0x4321, 0x4321, 0x43, 0x21, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x10);

// {87654321-4321-4321-4321-BA9876543211}
DEFINE_GUID(NETQOS_OUTBOUND_FILTER_V4_GUID,
    0x87654321, 0x4321, 0x4321, 0x43, 0x21, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x11);

// {87654321-4321-4321-4321-BA9876543212}
DEFINE_GUID(NETQOS_INBOUND_FILTER_V6_GUID,
    0x87654321, 0x4321, 0x4321, 0x43, 0x21, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x12);

// {87654321-4321-4321-4321-BA9876543213}
DEFINE_GUID(NETQOS_OUTBOUND_FILTER_V6_GUID,
    0x87654321, 0x4321, 0x4321, 0x43, 0x21, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x13);

//
// Forward declarations
//
VOID NTAPI NetQoSInboundCalloutV4(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
);

VOID NTAPI NetQoSOutboundCalloutV4(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
);

VOID NTAPI NetQoSInboundCalloutV6(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
);

VOID NTAPI NetQoSOutboundCalloutV6(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
);

NTSTATUS NTAPI NetQoSNotifyFn(
    IN FWPS_CALLOUT_NOTIFY_TYPE NotifyType,
    IN const GUID* FilterKey,
    IN const FWPS_FILTER* Filter
);

VOID NTAPI NetQoSFlowDeleteFn(
    IN UINT16 LayerId,
    IN UINT32 CalloutId,
    IN UINT64 FlowContext
);

//
// Register WFP callouts and filters
//
NTSTATUS
NetQoSRegisterWfpCallouts(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NTSTATUS status;
    FWPM_SESSION session = {0};
    FWPS_CALLOUT callout = {0};
    FWPM_CALLOUT mCallout = {0};
    FWPM_FILTER filter = {0};

    NetQoSDbgPrint("Registering WFP callouts");

    //
    // Open WFP engine session
    //
    session.flags = FWPM_SESSION_FLAG_DYNAMIC;
    
    status = FwpmEngineOpen(NULL, RPC_C_AUTHN_WINNT, NULL, &session, &DriverContext->WfpEngineHandle);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmEngineOpen failed: 0x%08X", status);
        return status;
    }

    //
    // Start a transaction
    //
    status = FwpmTransactionBegin(DriverContext->WfpEngineHandle, 0);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmTransactionBegin failed: 0x%08X", status);
        goto Cleanup;
    }

    //
    // Register IPv4 Inbound Callout
    //
    RtlZeroMemory(&callout, sizeof(callout));
    callout.calloutKey = NETQOS_INBOUND_CALLOUT_V4_GUID;
    callout.classifyFn = NetQoSInboundCalloutV4;
    callout.notifyFn = NetQoSNotifyFn;
    callout.flowDeleteFn = NetQoSFlowDeleteFn;
    callout.flags = 0;

    status = FwpsCalloutRegister(WdfDriverWdmGetDriverObject(WdfGetDriver()), &callout, &DriverContext->InboundCalloutIdV4);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpsCalloutRegister (IPv4 Inbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Add IPv4 Inbound Callout to engine
    //
    RtlZeroMemory(&mCallout, sizeof(mCallout));
    mCallout.calloutKey = NETQOS_INBOUND_CALLOUT_V4_GUID;
    mCallout.displayData.name = L"NetQoS IPv4 Inbound Callout";
    mCallout.displayData.description = L"NetQoS IPv4 Inbound Traffic Shaping Callout";
    mCallout.applicableLayer = FWPM_LAYER_INBOUND_IPPACKET_V4;
    mCallout.flags = 0;

    status = FwpmCalloutAdd(DriverContext->WfpEngineHandle, &mCallout, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmCalloutAdd (IPv4 Inbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Register IPv4 Outbound Callout
    //
    RtlZeroMemory(&callout, sizeof(callout));
    callout.calloutKey = NETQOS_OUTBOUND_CALLOUT_V4_GUID;
    callout.classifyFn = NetQoSOutboundCalloutV4;
    callout.notifyFn = NetQoSNotifyFn;
    callout.flowDeleteFn = NetQoSFlowDeleteFn;
    callout.flags = 0;

    status = FwpsCalloutRegister(WdfDriverWdmGetDriverObject(WdfGetDriver()), &callout, &DriverContext->OutboundCalloutIdV4);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpsCalloutRegister (IPv4 Outbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Add IPv4 Outbound Callout to engine
    //
    RtlZeroMemory(&mCallout, sizeof(mCallout));
    mCallout.calloutKey = NETQOS_OUTBOUND_CALLOUT_V4_GUID;
    mCallout.displayData.name = L"NetQoS IPv4 Outbound Callout";
    mCallout.displayData.description = L"NetQoS IPv4 Outbound Traffic Shaping Callout";
    mCallout.applicableLayer = FWPM_LAYER_OUTBOUND_IPPACKET_V4;
    mCallout.flags = 0;

    status = FwpmCalloutAdd(DriverContext->WfpEngineHandle, &mCallout, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmCalloutAdd (IPv4 Outbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Register IPv6 Inbound Callout
    //
    RtlZeroMemory(&callout, sizeof(callout));
    callout.calloutKey = NETQOS_INBOUND_CALLOUT_V6_GUID;
    callout.classifyFn = NetQoSInboundCalloutV6;
    callout.notifyFn = NetQoSNotifyFn;
    callout.flowDeleteFn = NetQoSFlowDeleteFn;
    callout.flags = 0;

    status = FwpsCalloutRegister(WdfDriverWdmGetDriverObject(WdfGetDriver()), &callout, &DriverContext->InboundCalloutIdV6);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpsCalloutRegister (IPv6 Inbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Add IPv6 Inbound Callout to engine
    //
    RtlZeroMemory(&mCallout, sizeof(mCallout));
    mCallout.calloutKey = NETQOS_INBOUND_CALLOUT_V6_GUID;
    mCallout.displayData.name = L"NetQoS IPv6 Inbound Callout";
    mCallout.displayData.description = L"NetQoS IPv6 Inbound Traffic Shaping Callout";
    mCallout.applicableLayer = FWPM_LAYER_INBOUND_IPPACKET_V6;
    mCallout.flags = 0;

    status = FwpmCalloutAdd(DriverContext->WfpEngineHandle, &mCallout, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmCalloutAdd (IPv6 Inbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Register IPv6 Outbound Callout
    //
    RtlZeroMemory(&callout, sizeof(callout));
    callout.calloutKey = NETQOS_OUTBOUND_CALLOUT_V6_GUID;
    callout.classifyFn = NetQoSOutboundCalloutV6;
    callout.notifyFn = NetQoSNotifyFn;
    callout.flowDeleteFn = NetQoSFlowDeleteFn;
    callout.flags = 0;

    status = FwpsCalloutRegister(WdfDriverWdmGetDriverObject(WdfGetDriver()), &callout, &DriverContext->OutboundCalloutIdV6);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpsCalloutRegister (IPv6 Outbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Add IPv6 Outbound Callout to engine
    //
    RtlZeroMemory(&mCallout, sizeof(mCallout));
    mCallout.calloutKey = NETQOS_OUTBOUND_CALLOUT_V6_GUID;
    mCallout.displayData.name = L"NetQoS IPv6 Outbound Callout";
    mCallout.displayData.description = L"NetQoS IPv6 Outbound Traffic Shaping Callout";
    mCallout.applicableLayer = FWPM_LAYER_OUTBOUND_IPPACKET_V6;
    mCallout.flags = 0;

    status = FwpmCalloutAdd(DriverContext->WfpEngineHandle, &mCallout, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmCalloutAdd (IPv6 Outbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Add filters for each callout
    //
    
    // IPv4 Inbound Filter
    RtlZeroMemory(&filter, sizeof(filter));
    filter.filterKey = NETQOS_INBOUND_FILTER_V4_GUID;
    filter.layerKey = FWPM_LAYER_INBOUND_IPPACKET_V4;
    filter.displayData.name = L"NetQoS IPv4 Inbound Filter";
    filter.displayData.description = L"NetQoS IPv4 Inbound Traffic Shaping Filter";
    filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    filter.action.calloutKey = NETQOS_INBOUND_CALLOUT_V4_GUID;
    filter.weight.type = FWP_UINT8;
    filter.weight.uint8 = 0x0F;  // High priority
    filter.numFilterConditions = 0;
    filter.filterCondition = NULL;

    status = FwpmFilterAdd(DriverContext->WfpEngineHandle, &filter, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmFilterAdd (IPv4 Inbound) failed: 0x%08X", status);
        goto Abort;
    }

    // IPv4 Outbound Filter
    RtlZeroMemory(&filter, sizeof(filter));
    filter.filterKey = NETQOS_OUTBOUND_FILTER_V4_GUID;
    filter.layerKey = FWPM_LAYER_OUTBOUND_IPPACKET_V4;
    filter.displayData.name = L"NetQoS IPv4 Outbound Filter";
    filter.displayData.description = L"NetQoS IPv4 Outbound Traffic Shaping Filter";
    filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    filter.action.calloutKey = NETQOS_OUTBOUND_CALLOUT_V4_GUID;
    filter.weight.type = FWP_UINT8;
    filter.weight.uint8 = 0x0F;  // High priority
    filter.numFilterConditions = 0;
    filter.filterCondition = NULL;

    status = FwpmFilterAdd(DriverContext->WfpEngineHandle, &filter, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmFilterAdd (IPv4 Outbound) failed: 0x%08X", status);
        goto Abort;
    }

    // IPv6 Inbound Filter
    RtlZeroMemory(&filter, sizeof(filter));
    filter.filterKey = NETQOS_INBOUND_FILTER_V6_GUID;
    filter.layerKey = FWPM_LAYER_INBOUND_IPPACKET_V6;
    filter.displayData.name = L"NetQoS IPv6 Inbound Filter";
    filter.displayData.description = L"NetQoS IPv6 Inbound Traffic Shaping Filter";
    filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    filter.action.calloutKey = NETQOS_INBOUND_CALLOUT_V6_GUID;
    filter.weight.type = FWP_UINT8;
    filter.weight.uint8 = 0x0F;  // High priority
    filter.numFilterConditions = 0;
    filter.filterCondition = NULL;

    status = FwpmFilterAdd(DriverContext->WfpEngineHandle, &filter, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmFilterAdd (IPv6 Inbound) failed: 0x%08X", status);
        goto Abort;
    }

    // IPv6 Outbound Filter
    RtlZeroMemory(&filter, sizeof(filter));
    filter.filterKey = NETQOS_OUTBOUND_FILTER_V6_GUID;
    filter.layerKey = FWPM_LAYER_OUTBOUND_IPPACKET_V6;
    filter.displayData.name = L"NetQoS IPv6 Outbound Filter";
    filter.displayData.description = L"NetQoS IPv6 Outbound Traffic Shaping Filter";
    filter.action.type = FWP_ACTION_CALLOUT_INSPECTION;
    filter.action.calloutKey = NETQOS_OUTBOUND_CALLOUT_V6_GUID;
    filter.weight.type = FWP_UINT8;
    filter.weight.uint8 = 0x0F;  // High priority
    filter.numFilterConditions = 0;
    filter.filterCondition = NULL;

    status = FwpmFilterAdd(DriverContext->WfpEngineHandle, &filter, NULL, NULL);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmFilterAdd (IPv6 Outbound) failed: 0x%08X", status);
        goto Abort;
    }

    //
    // Commit the transaction
    //
    status = FwpmTransactionCommit(DriverContext->WfpEngineHandle);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("FwpmTransactionCommit failed: 0x%08X", status);
        goto Cleanup;
    }

    NetQoSDbgPrint("WFP callouts registered successfully");
    return STATUS_SUCCESS;

Abort:
    FwpmTransactionAbort(DriverContext->WfpEngineHandle);
    
Cleanup:
    if (DriverContext->WfpEngineHandle != NULL) {
        FwpmEngineClose(DriverContext->WfpEngineHandle);
        DriverContext->WfpEngineHandle = NULL;
    }
    
    return status;
}

//
// Unregister WFP callouts
//
VOID
NetQoSUnregisterWfpCallouts(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    NetQoSDbgPrint("Unregistering WFP callouts");

    if (DriverContext->WfpEngineHandle != NULL) {
        // Remove filters (they will be automatically removed when the session closes)
        FwpmEngineClose(DriverContext->WfpEngineHandle);
        DriverContext->WfpEngineHandle = NULL;
    }

    // Unregister callouts
    if (DriverContext->InboundCalloutIdV4 != 0) {
        FwpsCalloutUnregisterById(DriverContext->InboundCalloutIdV4);
        DriverContext->InboundCalloutIdV4 = 0;
    }

    if (DriverContext->OutboundCalloutIdV4 != 0) {
        FwpsCalloutUnregisterById(DriverContext->OutboundCalloutIdV4);
        DriverContext->OutboundCalloutIdV4 = 0;
    }

    if (DriverContext->InboundCalloutIdV6 != 0) {
        FwpsCalloutUnregisterById(DriverContext->InboundCalloutIdV6);
        DriverContext->InboundCalloutIdV6 = 0;
    }

    if (DriverContext->OutboundCalloutIdV6 != 0) {
        FwpsCalloutUnregisterById(DriverContext->OutboundCalloutIdV6);
        DriverContext->OutboundCalloutIdV6 = 0;
    }

    NetQoSDbgPrint("WFP callouts unregistered");
}

//
// High-performance packet processing function with optimized fast path
//
VOID
NetQoSProcessPacket(
    _In_ const FWPS_INCOMING_VALUES* InFixedValues,
    _In_ const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    _Inout_ VOID* LayerData,
    _Out_ FWPS_CLASSIFY_OUT* ClassifyOut,
    _In_ BOOLEAN IsInbound,
    _In_ BOOLEAN IsIPv6
)
{
    PNET_BUFFER_LIST netBufferList = (PNET_BUFFER_LIST)LayerData;
    NETQOS_FLOW_KEY flowKey = {0};
    PNETQOS_FLOW flow;
    NTSTATUS status;
    UINT64 startCycles = NetQoSGetCycles();
    UINT32 currentCpu = KeGetCurrentProcessorNumber();
    PNETQOS_PERCPU_DATA perCpuData = &g_DriverContext.PerCpuData[currentCpu];

    UNREFERENCED_PARAMETER(InMetaValues);

    //
    // Fast path: Extract flow key with optimized parsing
    //
    status = NetQoSExtractFlowKeyFast(InFixedValues, &flowKey, IsIPv6);
    if (!NT_SUCCESS(status)) {
        perCpuData->SlowPathHits++;
        NetQoSDbgPrint("Failed to extract flow key: 0x%08X", status);
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    //
    // Optimized flow lookup with cache-friendly hash
    //
    UINT32 flowHash = NetQoSFastHash((PUCHAR)&flowKey, sizeof(flowKey), 0x9E3779B9);
    flow = NetQoSFindOrCreateFlowFast(&g_DriverContext, &flowKey, flowHash);
    if (flow == NULL) {
        perCpuData->SlowPathHits++;
        NetQoSDbgPrint("Failed to find or create flow");
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    //
    // Fast path: Check if we can process immediately without queueing
    //
    UINT32 packetSize = NetQoSCalculatePacketSizeFast(netBufferList);
    PNETQOS_TOKEN_BUCKET bucket = IsInbound ? &g_DriverContext.IngressBucket : &g_DriverContext.EgressBucket;
    
    if (NetQoSCanProcessImmediately(flow, bucket, packetSize)) {
        //
        // Fast path: Immediate processing
        //
        if (NetQoSConsumeTokens(bucket, packetSize)) {
            // Update CAKE isolation if enabled
            if (g_DriverContext.Config.CakeTripleIsolate) {
                NetQoSUpdateCakeIsolation(flow, packetSize);
            }
            
            perCpuData->FastPathHits++;
            perCpuData->PacketsProcessed++;
            perCpuData->BytesProcessed += packetSize;
            
            // Measure and record latency
            UINT64 endCycles = NetQoSGetCycles();
            perCpuData->CyclesSpent += (endCycles - startCycles);
            
            NetQoSReleaseFlow(flow);
            ClassifyOut->actionType = FWP_ACTION_CONTINUE;
            return;
        }
    }

    //
    // Slow path: Clone and queue the packet
    //
    PNET_BUFFER_LIST clonedNbl = NULL;
    status = FwpsAllocateCloneNetBufferList(netBufferList, NULL, NULL, 0, &clonedNbl);
    if (!NT_SUCCESS(status)) {
        perCpuData->SlowPathHits++;
        NetQoSDbgPrint("Failed to clone NET_BUFFER_LIST: 0x%08X", status);
        NetQoSReleaseFlow(flow);
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    //
    // Enqueue packet for deferred processing
    //
    status = NetQoSEnqueuePacket(flow, clonedNbl);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to enqueue packet: 0x%08X", status);
        FwpsFreeCloneNetBufferList(clonedNbl, 0);
        NetQoSReleaseFlow(flow);
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    //
    // Signal worker thread for batch processing
    //
    KeSetEvent(&g_DriverContext.WorkerEvent, IO_NO_INCREMENT, FALSE);

    //
    // Block the original packet (we'll reinject our processed copy)
    //
    ClassifyOut->actionType = FWP_ACTION_BLOCK;
    ClassifyOut->rights &= ~FWPS_RIGHT_ACTION_WRITE;

    perCpuData->SlowPathHits++;
    perCpuData->PacketsProcessed++;
    perCpuData->BytesProcessed += packetSize;
    
    // Measure and record latency
    UINT64 endCycles = NetQoSGetCycles();
    perCpuData->CyclesSpent += (endCycles - startCycles);

    NetQoSReleaseFlow(flow);
}

//
// Fast flow key extraction optimized for common cases
//
NTSTATUS
NetQoSExtractFlowKeyFast(
    _In_ const FWPS_INCOMING_VALUES* InFixedValues,
    _Out_ PNETQOS_FLOW_KEY FlowKey,
    _In_ BOOLEAN IsIPv6
)
{
    // Zero memory with optimized clear
    __stosb((PUCHAR)FlowKey, 0, sizeof(NETQOS_FLOW_KEY));

    if (IsIPv6) {
        FlowKey->IpVersion = 6;
        
        // Fast IPv6 address copy using 64-bit operations
        PUINT64 src = (PUINT64)InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_REMOTE_ADDRESS].value.byteArray16;
        PUINT64 dst = (PUINT64)InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_LOCAL_ADDRESS].value.byteArray16;
        
        if (src && dst) {
            PUINT64 srcAddr = (PUINT64)FlowKey->Address.IPv6.SrcIPv6;
            PUINT64 dstAddr = (PUINT64)FlowKey->Address.IPv6.DstIPv6;
            
            srcAddr[0] = src[0];
            srcAddr[1] = src[1];
            dstAddr[0] = dst[0];
            dstAddr[1] = dst[1];
        }
    } else {
        FlowKey->IpVersion = 4;
        
        // Fast IPv4 address extraction
        FlowKey->Address.IPv4.SrcIPv4 = InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32;
        FlowKey->Address.IPv4.DstIPv4 = InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32;
    }

    // Extract protocol
    FlowKey->Protocol = InFixedValues->incomingValue[IsIPv6 ? FWPS_FIELD_INBOUND_IPPACKET_V6_IP_PROTOCOL : FWPS_FIELD_INBOUND_IPPACKET_V4_IP_PROTOCOL].value.uint8;

    // Fast port extraction for TCP/UDP (simplified for performance)
    if (FlowKey->Protocol == IPPROTO_TCP || FlowKey->Protocol == IPPROTO_UDP) {
        // Note: This is a simplified version that doesn't parse packet data
        // In practice, you might want to cache port information from transport layer
        FlowKey->SrcPort = 0;
        FlowKey->DstPort = 0;
    }

    return STATUS_SUCCESS;
}

//
// Fast packet size calculation
//
UINT32
NetQoSCalculatePacketSizeFast(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    PNET_BUFFER netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return 0;
    }

    UINT32 totalSize = NET_BUFFER_DATA_LENGTH(netBuffer);
    
    // Add Ethernet overhead (simplified)
    totalSize += 18; // Ethernet header + FCS

    return totalSize;
}

//
// Check if packet can be processed immediately (fast path)
//
BOOLEAN
NetQoSCanProcessImmediately(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNETQOS_TOKEN_BUCKET Bucket,
    _In_ UINT32 PacketSize
)
{
    // Fast path conditions:
    // 1. Flow queue is empty (no buffering needed)
    // 2. Token bucket has enough tokens
    // 3. Flow is not in CoDel dropping state
    
    return IsListEmpty(&Flow->PacketQueue) &&
           (Bucket->Tokens >= (UINT64)PacketSize * 8) &&
           !Flow->CoDelState.Dropping;
}

//
// Optimized flow lookup with prefetching
//
PNETQOS_FLOW
NetQoSFindOrCreateFlowFast(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW_KEY FlowKey,
    _In_ UINT32 FlowHash
)
{
    UINT32 bucket = NETQOS_HASH_BUCKET(FlowHash);
    UINT32 way = NETQOS_HASH_WAY(FlowHash);
    
    // Prefetch the hash bucket for better cache performance
    NetQoSPrefetchMemory(&DriverContext->FlowHashTable[bucket * NETQOS_HASH_WAYS]);
    
    KIRQL oldIrql;
    KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

    //
    // Look for existing flow in preferred way first
    //
    ULONG index = bucket * NETQOS_HASH_WAYS + way;
    PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;
    
    while (entry != &DriverContext->FlowHashTable[index]) {
        PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
        
        // Prefetch next flow for better cache performance
        if (entry->Flink != &DriverContext->FlowHashTable[index]) {
            PNETQOS_FLOW nextFlow = CONTAINING_RECORD(entry->Flink, NETQOS_FLOW, ListEntry);
            NetQoSPrefetchMemory(&nextFlow->Key);
        }
        
        if (NetQoSFastMemoryCompare((PUCHAR)&flow->Key, (PUCHAR)FlowKey, sizeof(NETQOS_FLOW_KEY))) {
            // Found existing flow - update activity and return
            KeQuerySystemTime(&flow->LastActivity);
            InterlockedIncrement(&flow->RefCount);
            KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
            return flow;
        }
        
        entry = entry->Flink;
    }

    //
    // Flow not found - use regular creation path
    //
    KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    
    return NetQoSFindOrCreateFlow(DriverContext, FlowKey);
}

//
// IPv4 Inbound Callout
//
VOID NTAPI
NetQoSInboundCalloutV4(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
)
{
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    if (LayerData == NULL) {
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    NetQoSProcessPacket(InFixedValues, InMetaValues, LayerData, ClassifyOut, TRUE, FALSE);
}

//
// IPv4 Outbound Callout
//
VOID NTAPI
NetQoSOutboundCalloutV4(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
)
{
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    if (LayerData == NULL) {
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    NetQoSProcessPacket(InFixedValues, InMetaValues, LayerData, ClassifyOut, FALSE, FALSE);
}

//
// IPv6 Inbound Callout
//
VOID NTAPI
NetQoSInboundCalloutV6(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
)
{
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    if (LayerData == NULL) {
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    NetQoSProcessPacket(InFixedValues, InMetaValues, LayerData, ClassifyOut, TRUE, TRUE);
}

//
// IPv6 Outbound Callout
//
VOID NTAPI
NetQoSOutboundCalloutV6(
    IN const FWPS_INCOMING_VALUES* InFixedValues,
    IN const FWPS_INCOMING_METADATA_VALUES* InMetaValues,
    IN OUT VOID* LayerData,
    IN OPTIONAL const void* ClassifyContext,
    IN const FWPS_FILTER* Filter,
    IN UINT64 FlowContext,
    OUT FWPS_CLASSIFY_OUT* ClassifyOut
)
{
    UNREFERENCED_PARAMETER(ClassifyContext);
    UNREFERENCED_PARAMETER(Filter);
    UNREFERENCED_PARAMETER(FlowContext);

    if (LayerData == NULL) {
        ClassifyOut->actionType = FWP_ACTION_CONTINUE;
        return;
    }

    NetQoSProcessPacket(InFixedValues, InMetaValues, LayerData, ClassifyOut, FALSE, TRUE);
}

//
// Notification callback
//
NTSTATUS NTAPI
NetQoSNotifyFn(
    IN FWPS_CALLOUT_NOTIFY_TYPE NotifyType,
    IN const GUID* FilterKey,
    IN const FWPS_FILTER* Filter
)
{
    UNREFERENCED_PARAMETER(FilterKey);
    UNREFERENCED_PARAMETER(Filter);

    switch (NotifyType) {
    case FWPS_CALLOUT_NOTIFY_ADD_FILTER:
        NetQoSDbgPrint("Filter added notification");
        break;
    case FWPS_CALLOUT_NOTIFY_DELETE_FILTER:
        NetQoSDbgPrint("Filter deleted notification");
        break;
    default:
        break;
    }

    return STATUS_SUCCESS;
}

//
// Flow delete callback
//
VOID NTAPI
NetQoSFlowDeleteFn(
    IN UINT16 LayerId,
    IN UINT32 CalloutId,
    IN UINT64 FlowContext
)
{
    UNREFERENCED_PARAMETER(LayerId);
    UNREFERENCED_PARAMETER(CalloutId);
    UNREFERENCED_PARAMETER(FlowContext);

    NetQoSDbgPrint("Flow deleted");
}

//
// Extract flow key from WFP values with packet parsing
//
NTSTATUS
NetQoSExtractFlowKey(
    _In_ const FWPS_INCOMING_VALUES* InFixedValues,
    _Out_ PNETQOS_FLOW_KEY FlowKey,
    _In_ BOOLEAN IsIPv6
)
{
    RtlZeroMemory(FlowKey, sizeof(NETQOS_FLOW_KEY));

    if (IsIPv6) {
        FlowKey->IpVersion = 6;
        
        // Extract IPv6 addresses
        if (InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_LOCAL_ADDRESS].value.byteArray16 != NULL) {
            RtlCopyMemory(FlowKey->Address.IPv6.DstIPv6,
                         InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_LOCAL_ADDRESS].value.byteArray16,
                         16);
        }
        
        if (InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_REMOTE_ADDRESS].value.byteArray16 != NULL) {
            RtlCopyMemory(FlowKey->Address.IPv6.SrcIPv6,
                         InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V6_IP_REMOTE_ADDRESS].value.byteArray16,
                         16);
        }
    } else {
        FlowKey->IpVersion = 4;
        
        // Extract IPv4 addresses
        FlowKey->Address.IPv4.DstIPv4 = InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_LOCAL_ADDRESS].value.uint32;
        FlowKey->Address.IPv4.SrcIPv4 = InFixedValues->incomingValue[FWPS_FIELD_INBOUND_IPPACKET_V4_IP_REMOTE_ADDRESS].value.uint32;
    }

    // Extract protocol
    FlowKey->Protocol = InFixedValues->incomingValue[IsIPv6 ? FWPS_FIELD_INBOUND_IPPACKET_V6_IP_PROTOCOL : FWPS_FIELD_INBOUND_IPPACKET_V4_IP_PROTOCOL].value.uint8;

    // Extract ports for TCP/UDP by parsing the packet
    if (FlowKey->Protocol == IPPROTO_TCP || FlowKey->Protocol == IPPROTO_UDP) {
        NTSTATUS status = NetQoSExtractPortsFromPacket(InFixedValues, FlowKey, IsIPv6);
        if (!NT_SUCCESS(status)) {
            // Fallback to zero ports if extraction fails
            FlowKey->SrcPort = 0;
            FlowKey->DstPort = 0;
        }
    }

    return STATUS_SUCCESS;
}

//
// Extract TCP/UDP ports from packet data
//
NTSTATUS
NetQoSExtractPortsFromPacket(
    _In_ const FWPS_INCOMING_VALUES* InFixedValues,
    _Inout_ PNETQOS_FLOW_KEY FlowKey,
    _In_ BOOLEAN IsIPv6
)
{
    PNET_BUFFER_LIST netBufferList = NULL;
    PNET_BUFFER netBuffer = NULL;
    PUCHAR packetData = NULL;
    SIZE_T packetLength = 0;
    UINT32 ipHeaderLength = 0;
    PUCHAR transportHeader = NULL;

    // Get the NET_BUFFER_LIST from the classify data
    // Note: This assumes the packet data is available in the classify context
    // In practice, you might need to use different methods to access packet data
    
    // For IPv4
    if (!IsIPv6) {
        ipHeaderLength = 20; // Minimum IPv4 header length
        
        // Check if we have enough data for IP header + transport header
        if (packetLength < ipHeaderLength + 4) { // Need at least 4 bytes for ports
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        
        // Parse IPv4 header to get actual header length
        if (packetData != NULL) {
            UINT8 ihl = (packetData[0] & 0x0F) * 4; // Internet Header Length in 32-bit words
            if (ihl >= 20 && ihl <= 60) {
                ipHeaderLength = ihl;
            }
        }
    } else {
        ipHeaderLength = 40; // IPv6 header length
        
        // IPv6 may have extension headers - for now, assume basic header
        // In production, you'd need to parse extension headers
    }
    
    // Extract ports from transport header
    if (packetData != NULL && packetLength >= ipHeaderLength + 4) {
        transportHeader = packetData + ipHeaderLength;
        
        if (FlowKey->Protocol == IPPROTO_TCP || FlowKey->Protocol == IPPROTO_UDP) {
            // Both TCP and UDP have the same port layout at the beginning
            FlowKey->SrcPort = RtlUshortByteSwap(*(PUSHORT)(transportHeader + 0));
            FlowKey->DstPort = RtlUshortByteSwap(*(PUSHORT)(transportHeader + 2));
            return STATUS_SUCCESS;
        }
    }
    
    return STATUS_UNSUCCESSFUL;
}

//
// Injection completion routine
//
VOID NTAPI
NetQoSInjectComplete(
    _In_ VOID* Context,
    _Inout_ NET_BUFFER_LIST* NetBufferList,
    _In_ BOOLEAN DispatchLevel
)
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(DispatchLevel);

    //
    // Free the cloned NET_BUFFER_LIST
    //
    FwpsFreeCloneNetBufferList(NetBufferList, 0);
}
