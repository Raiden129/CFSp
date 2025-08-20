//
// NetQoS Driver - IOCTL Handler
// User-mode service communication interface
//

#include "netqos_common.h"

//
// IOCTL handler for device control requests
//
VOID
NetQoSEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
)
{
    NTSTATUS status = STATUS_SUCCESS;
    size_t bytesReturned = 0;
    PVOID inputBuffer = NULL;
    PVOID outputBuffer = NULL;
    
    UNREFERENCED_PARAMETER(Queue);

    NetQoSDbgPrint("IOCTL received: 0x%08X", IoControlCode);

    //
    // Get input and output buffers
    //
    if (InputBufferLength > 0) {
        status = WdfRequestRetrieveInputBuffer(Request, InputBufferLength, &inputBuffer, NULL);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to retrieve input buffer: 0x%08X", status);
            goto Complete;
        }
    }

    if (OutputBufferLength > 0) {
        status = WdfRequestRetrieveOutputBuffer(Request, OutputBufferLength, &outputBuffer, NULL);
        if (!NT_SUCCESS(status)) {
            NetQoSDbgPrint("Failed to retrieve output buffer: 0x%08X", status);
            goto Complete;
        }
    }

    //
    // Process the IOCTL
    //
    switch (IoControlCode) {
    case IOCTL_NETQOS_SET_BANDWIDTH:
        status = NetQoSHandleSetBandwidth(inputBuffer, InputBufferLength, &bytesReturned);
        break;

    case IOCTL_NETQOS_GET_STATS:
        status = NetQoSHandleGetStats(outputBuffer, OutputBufferLength, &bytesReturned);
        break;

    case IOCTL_NETQOS_SET_PRESET:
        status = NetQoSHandleSetPreset(inputBuffer, InputBufferLength, &bytesReturned);
        break;

    case IOCTL_NETQOS_LIST_FLOWS:
        status = NetQoSHandleListFlows(outputBuffer, OutputBufferLength, &bytesReturned);
        break;

    case IOCTL_NETQOS_SET_DSCP_POLICY:
        status = NetQoSHandleSetDscpPolicy(inputBuffer, InputBufferLength, &bytesReturned);
        break;

    case IOCTL_NETQOS_ENABLE_CAKE_FEATURES:
        status = NetQoSHandleEnableCakeFeatures(inputBuffer, InputBufferLength, &bytesReturned);
        break;

    default:
        NetQoSDbgPrint("Unknown IOCTL: 0x%08X", IoControlCode);
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

Complete:
    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
}

//
// Handle bandwidth configuration
//
NTSTATUS
NetQoSHandleSetBandwidth(
    _In_ PVOID InputBuffer,
    _In_ size_t InputBufferLength,
    _Out_ size_t* BytesReturned
)
{
    PNETQOS_BANDWIDTH_CONFIG config;
    NTSTATUS status;

    *BytesReturned = 0;

    if (InputBufferLength < sizeof(NETQOS_BANDWIDTH_CONFIG)) {
        NetQoSDbgPrint("Invalid input buffer size for bandwidth config");
        return STATUS_BUFFER_TOO_SMALL;
    }

    config = (PNETQOS_BANDWIDTH_CONFIG)InputBuffer;

    //
    // Validate bandwidth values
    //
    if (config->IngressBandwidth < NETQOS_MIN_BANDWIDTH_BPS ||
        config->IngressBandwidth > NETQOS_MAX_BANDWIDTH_BPS ||
        config->EgressBandwidth < NETQOS_MIN_BANDWIDTH_BPS ||
        config->EgressBandwidth > NETQOS_MAX_BANDWIDTH_BPS) {
        
        NetQoSDbgPrint("Invalid bandwidth values: ingress=%llu, egress=%llu",
                       config->IngressBandwidth, config->EgressBandwidth);
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Update token bucket rates
    //
    status = NetQoSUpdateTokenBucketRate(&g_DriverContext.IngressBucket, config->IngressBandwidth);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to update ingress bandwidth: 0x%08X", status);
        return status;
    }

    status = NetQoSUpdateTokenBucketRate(&g_DriverContext.EgressBucket, config->EgressBandwidth);
    if (!NT_SUCCESS(status)) {
        NetQoSDbgPrint("Failed to update egress bandwidth: 0x%08X", status);
        return status;
    }

    //
    // Update configuration
    //
    g_DriverContext.Config.IngressBandwidth = config->IngressBandwidth;
    g_DriverContext.Config.EgressBandwidth = config->EgressBandwidth;

    NetQoSDbgPrint("Updated bandwidth: ingress=%llu bps, egress=%llu bps",
                   config->IngressBandwidth, config->EgressBandwidth);

    return STATUS_SUCCESS;
}

//
// Handle statistics request
//
NTSTATUS
NetQoSHandleGetStats(
    _Out_ PVOID OutputBuffer,
    _In_ size_t OutputBufferLength,
    _Out_ size_t* BytesReturned
)
{
    PNETQOS_GLOBAL_STATS stats;

    *BytesReturned = 0;

    if (OutputBufferLength < sizeof(NETQOS_GLOBAL_STATS)) {
        NetQoSDbgPrint("Output buffer too small for global stats");
        return STATUS_BUFFER_TOO_SMALL;
    }

    stats = (PNETQOS_GLOBAL_STATS)OutputBuffer;

    //
    // Copy global statistics
    //
    RtlCopyMemory(stats, &g_DriverContext.GlobalStats, sizeof(NETQOS_GLOBAL_STATS));

    //
    // Add current token bucket status
    //
    UINT64 ingressTokens, ingressCapacity, ingressRate;
    UINT64 egressTokens, egressCapacity, egressRate;

    NetQoSGetTokenBucketStatus(&g_DriverContext.IngressBucket,
                              &ingressTokens, &ingressCapacity, &ingressRate);
    NetQoSGetTokenBucketStatus(&g_DriverContext.EgressBucket,
                              &egressTokens, &egressCapacity, &egressRate);

    *BytesReturned = sizeof(NETQOS_GLOBAL_STATS);

    NetQoSDbgPrint("Returned global statistics: %llu packets processed",
                   stats->TotalPacketsProcessed);

    return STATUS_SUCCESS;
}

//
// Handle preset configuration
//
NTSTATUS
NetQoSHandleSetPreset(
    _In_ PVOID InputBuffer,
    _In_ size_t InputBufferLength,
    _Out_ size_t* BytesReturned
)
{
    PNETQOS_PRESET_CONFIG preset;
    NTSTATUS status;

    *BytesReturned = 0;

    if (InputBufferLength < sizeof(NETQOS_PRESET_CONFIG)) {
        NetQoSDbgPrint("Invalid input buffer size for preset config");
        return STATUS_BUFFER_TOO_SMALL;
    }

    preset = (PNETQOS_PRESET_CONFIG)InputBuffer;

    NetQoSDbgPrint("Setting preset %u: ingress=%llu, egress=%llu, priority=%u, low_latency=%s",
                   preset->PresetId, preset->IngressBandwidth, preset->EgressBandwidth,
                   preset->Priority, preset->LowLatency ? "true" : "false");

    //
    // Apply preset-specific configuration
    //
    switch (preset->PresetId) {
    case 0: // Gaming preset
        g_DriverContext.Config.CodelTarget = 1000; // 1ms target for gaming
        g_DriverContext.Config.DefaultDscp = 46;   // EF (Expedited Forwarding)
        break;

    case 1: // Streaming preset
        g_DriverContext.Config.CodelTarget = 10000; // 10ms target for streaming
        g_DriverContext.Config.DefaultDscp = 34;    // AF41
        break;

    case 2: // Bulk preset
        g_DriverContext.Config.CodelTarget = 100000; // 100ms target for bulk
        g_DriverContext.Config.DefaultDscp = 10;     // AF11
        break;

    default:
        NetQoSDbgPrint("Unknown preset ID: %u", preset->PresetId);
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Update bandwidth settings
    //
    status = NetQoSUpdateTokenBucketRate(&g_DriverContext.IngressBucket, preset->IngressBandwidth);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    status = NetQoSUpdateTokenBucketRate(&g_DriverContext.EgressBucket, preset->EgressBandwidth);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    //
    // Update configuration
    //
    g_DriverContext.Config.IngressBandwidth = preset->IngressBandwidth;
    g_DriverContext.Config.EgressBandwidth = preset->EgressBandwidth;

    return STATUS_SUCCESS;
}

//
// Handle flow listing request
//
NTSTATUS
NetQoSHandleListFlows(
    _Out_ PVOID OutputBuffer,
    _In_ size_t OutputBufferLength,
    _Out_ size_t* BytesReturned
)
{
    PNETQOS_FLOW_INFO flowInfoArray;
    UINT32 maxFlows;
    UINT32 flowCount = 0;
    
    *BytesReturned = 0;

    if (OutputBufferLength < sizeof(NETQOS_FLOW_INFO)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    flowInfoArray = (PNETQOS_FLOW_INFO)OutputBuffer;
    maxFlows = (UINT32)(OutputBufferLength / sizeof(NETQOS_FLOW_INFO));

    //
    // Iterate through flow hash table
    //
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS && flowCount < maxFlows; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&g_DriverContext.HashTableLock[bucket], &oldIrql);

        for (UINT32 way = 0; way < NETQOS_HASH_WAYS && flowCount < maxFlows; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = g_DriverContext.FlowHashTable[index].Flink;

            while (entry != &g_DriverContext.FlowHashTable[index] && flowCount < maxFlows) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                
                //
                // Copy flow information
                //
                RtlCopyMemory(&flowInfoArray[flowCount].Key, &flow->Key, sizeof(NETQOS_FLOW_KEY));
                RtlCopyMemory(&flowInfoArray[flowCount].Stats, &flow->Stats, sizeof(NETQOS_FLOW_STATS));
                flowInfoArray[flowCount].Priority = flow->Priority;
                flowInfoArray[flowCount].QueueDepth = flow->QueueLength;
                
                flowCount++;
                entry = entry->Flink;
            }
        }

        KeReleaseSpinLock(&g_DriverContext.HashTableLock[bucket], oldIrql);
    }

    *BytesReturned = flowCount * sizeof(NETQOS_FLOW_INFO);

    NetQoSDbgPrint("Listed %u flows", flowCount);
    return STATUS_SUCCESS;
}

//
// Handle DSCP policy configuration
//
NTSTATUS
NetQoSHandleSetDscpPolicy(
    _In_ PVOID InputBuffer,
    _In_ size_t InputBufferLength,
    _Out_ size_t* BytesReturned
)
{
    PUINT8 dscpValue;

    *BytesReturned = 0;

    if (InputBufferLength < sizeof(UINT8)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    dscpValue = (PUINT8)InputBuffer;

    if (*dscpValue > 63) {
        NetQoSDbgPrint("Invalid DSCP value: %u", *dscpValue);
        return STATUS_INVALID_PARAMETER;
    }

    g_DriverContext.Config.DefaultDscp = *dscpValue;

    NetQoSDbgPrint("Set default DSCP to %u", *dscpValue);
    return STATUS_SUCCESS;
}

//
// Handle Cake features configuration
//
NTSTATUS
NetQoSHandleEnableCakeFeatures(
    _In_ PVOID InputBuffer,
    _In_ size_t InputBufferLength,
    _Out_ size_t* BytesReturned
)
{
    typedef struct _CAKE_FEATURES_CONFIG {
        BOOLEAN TripleIsolate;
        BOOLEAN AckFilter;
        BOOLEAN OverheadCompensation;
        UINT32 OverheadBytes;
    } CAKE_FEATURES_CONFIG, *PCAKE_FEATURES_CONFIG;

    PCAKE_FEATURES_CONFIG config;

    *BytesReturned = 0;

    if (InputBufferLength < sizeof(CAKE_FEATURES_CONFIG)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    config = (PCAKE_FEATURES_CONFIG)InputBuffer;

    //
    // Update Cake feature flags
    //
    g_DriverContext.Config.CakeTripleIsolate = config->TripleIsolate;
    g_DriverContext.Config.CakeAckFilter = config->AckFilter;

    NetQoSDbgPrint("Cake features: triple_isolate=%s, ack_filter=%s, overhead=%u",
                   config->TripleIsolate ? "enabled" : "disabled",
                   config->AckFilter ? "enabled" : "disabled",
                   config->OverheadBytes);

    return STATUS_SUCCESS;
}

//
// Validate IOCTL parameters
//
NTSTATUS
NetQoSValidateIoctlParams(
    _In_ ULONG IoControlCode,
    _In_ size_t InputBufferLength,
    _In_ size_t OutputBufferLength
)
{
    switch (IoControlCode) {
    case IOCTL_NETQOS_SET_BANDWIDTH:
        if (InputBufferLength < sizeof(NETQOS_BANDWIDTH_CONFIG)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        break;

    case IOCTL_NETQOS_GET_STATS:
        if (OutputBufferLength < sizeof(NETQOS_GLOBAL_STATS)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        break;

    case IOCTL_NETQOS_SET_PRESET:
        if (InputBufferLength < sizeof(NETQOS_PRESET_CONFIG)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        break;

    case IOCTL_NETQOS_LIST_FLOWS:
        if (OutputBufferLength < sizeof(NETQOS_FLOW_INFO)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        break;

    case IOCTL_NETQOS_SET_DSCP_POLICY:
        if (InputBufferLength < sizeof(UINT8)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        break;

    case IOCTL_NETQOS_ENABLE_CAKE_FEATURES:
        if (InputBufferLength < sizeof(BOOLEAN) * 2 + sizeof(UINT32)) {
            return STATUS_BUFFER_TOO_SMALL;
        }
        break;

    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    return STATUS_SUCCESS;
}
