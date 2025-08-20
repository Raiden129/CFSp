//
// NetQoS Driver - Statistics and Monitoring
// Performance counters and flow statistics
//

#include "netqos_common.h"

//
// Update per-flow statistics
//
VOID
NetQoSUpdateFlowStats(
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 PacketSize,
    _In_ BOOLEAN Dropped
)
{
    LARGE_INTEGER currentTime;
    KeQuerySystemTime(&currentTime);

    if (Dropped) {
        InterlockedIncrement64((PLONG64)&Flow->Stats.PacketsDropped);
        InterlockedAdd64((PLONG64)&Flow->Stats.BytesDropped, PacketSize);
    } else {
        InterlockedIncrement64((PLONG64)&Flow->Stats.PacketsDequeued);
        InterlockedAdd64((PLONG64)&Flow->Stats.BytesDequeued, PacketSize);
    }

    //
    // Update current queue depth
    //
    Flow->Stats.CurrentQueueDepth = Flow->QueueLength;
    
    //
    // Update last activity timestamp
    //
    Flow->Stats.LastActivity = currentTime;
    Flow->LastActivity = currentTime;
}

//
// Update global driver statistics
//
VOID
NetQoSUpdateGlobalStats(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ UINT32 PacketSize,
    _In_ BOOLEAN Dropped
)
{
    if (Dropped) {
        InterlockedIncrement64((PLONG64)&DriverContext->GlobalStats.TotalPacketsDropped);
        InterlockedAdd64((PLONG64)&DriverContext->GlobalStats.TotalBytesDropped, PacketSize);
    } else {
        InterlockedIncrement64((PLONG64)&DriverContext->GlobalStats.TotalPacketsProcessed);
        InterlockedAdd64((PLONG64)&DriverContext->GlobalStats.TotalBytesProcessed, PacketSize);
    }
}

//
// Get comprehensive driver statistics
//
NTSTATUS
NetQoSGetDriverStats(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _Out_ PNETQOS_GLOBAL_STATS Stats
)
{
    if (DriverContext == NULL || Stats == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Copy current statistics
    //
    RtlCopyMemory(Stats, &DriverContext->GlobalStats, sizeof(NETQOS_GLOBAL_STATS));

    //
    // Count active flows
    //
    UINT32 activeFlows = 0;
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

            while (entry != &DriverContext->FlowHashTable[index]) {
                activeFlows++;
                entry = entry->Flink;
            }
        }

        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }

    Stats->ActiveFlows = activeFlows;

    return STATUS_SUCCESS;
}

//
// Reset all statistics
//
NTSTATUS
NetQoSResetStats(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    if (DriverContext == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Reset global statistics
    //
    RtlZeroMemory(&DriverContext->GlobalStats, sizeof(NETQOS_GLOBAL_STATS));
    KeQuerySystemTime(&DriverContext->GlobalStats.UptimeStart);

    //
    // Reset per-flow statistics
    //
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

            while (entry != &DriverContext->FlowHashTable[index]) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                RtlZeroMemory(&flow->Stats, sizeof(NETQOS_FLOW_STATS));
                entry = entry->Flink;
            }
        }

        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }

    NetQoSDbgPrint("All statistics reset");
    return STATUS_SUCCESS;
}

//
// Get top flows by various metrics
//
NTSTATUS
NetQoSGetTopFlows(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _Out_writes_(MaxFlows) PNETQOS_FLOW_INFO FlowArray,
    _In_ UINT32 MaxFlows,
    _In_ NETQOS_SORT_CRITERIA SortBy,
    _Out_ PUINT32 FlowCount
)
{
    typedef struct _FLOW_METRIC {
        PNETQOS_FLOW Flow;
        UINT64 Metric;
    } FLOW_METRIC, *PFLOW_METRIC;

    PFLOW_METRIC metrics = NULL;
    UINT32 totalFlows = 0;
    NTSTATUS status = STATUS_SUCCESS;

    *FlowCount = 0;

    //
    // Count total flows first
    //
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

            while (entry != &DriverContext->FlowHashTable[index]) {
                totalFlows++;
                entry = entry->Flink;
            }
        }

        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }

    if (totalFlows == 0) {
        return STATUS_SUCCESS;
    }

    //
    // Allocate array for sorting
    //
    metrics = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(FLOW_METRIC) * totalFlows,
        NETQOS_TAG_STATS);

    if (metrics == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // Collect flow metrics
    //
    UINT32 flowIndex = 0;
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

            while (entry != &DriverContext->FlowHashTable[index] && flowIndex < totalFlows) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                
                metrics[flowIndex].Flow = flow;
                
                //
                // Calculate metric based on sort criteria
                //
                switch (SortBy) {
                case NETQOS_SORT_BY_BYTES:
                    metrics[flowIndex].Metric = flow->Stats.BytesEnqueued;
                    break;
                case NETQOS_SORT_BY_PACKETS:
                    metrics[flowIndex].Metric = flow->Stats.PacketsEnqueued;
                    break;
                case NETQOS_SORT_BY_DROPS:
                    metrics[flowIndex].Metric = flow->Stats.PacketsDropped;
                    break;
                case NETQOS_SORT_BY_QUEUE_DEPTH:
                    metrics[flowIndex].Metric = flow->QueueLength;
                    break;
                default:
                    metrics[flowIndex].Metric = flow->Stats.BytesEnqueued;
                    break;
                }
                
                flowIndex++;
                entry = entry->Flink;
            }
        }

        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }

    //
    // Simple bubble sort for top flows (good enough for small arrays)
    //
    for (UINT32 i = 0; i < totalFlows - 1; i++) {
        for (UINT32 j = 0; j < totalFlows - i - 1; j++) {
            if (metrics[j].Metric < metrics[j + 1].Metric) {
                FLOW_METRIC temp = metrics[j];
                metrics[j] = metrics[j + 1];
                metrics[j + 1] = temp;
            }
        }
    }

    //
    // Copy top flows to output array
    //
    UINT32 copyCount = min(MaxFlows, totalFlows);
    for (UINT32 i = 0; i < copyCount; i++) {
        PNETQOS_FLOW flow = metrics[i].Flow;
        
        RtlCopyMemory(&FlowArray[i].Key, &flow->Key, sizeof(NETQOS_FLOW_KEY));
        RtlCopyMemory(&FlowArray[i].Stats, &flow->Stats, sizeof(NETQOS_FLOW_STATS));
        FlowArray[i].Priority = flow->Priority;
        FlowArray[i].QueueDepth = flow->QueueLength;
    }

    *FlowCount = copyCount;

    ExFreePoolWithTag(metrics, NETQOS_TAG_STATS);
    return status;
}

//
// Calculate bandwidth utilization
//
NTSTATUS
NetQoSGetBandwidthUtilization(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _Out_ PUINT64 IngressUtilization,
    _Out_ PUINT64 EgressUtilization
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    UINT64 bytesPerSecond;

    KeQuerySystemTime(&currentTime);
    timeDiff.QuadPart = currentTime.QuadPart - DriverContext->GlobalStats.UptimeStart.QuadPart;

    //
    // Calculate utilization based on total bytes processed
    //
    if (timeDiff.QuadPart > 0) {
        UINT64 seconds = timeDiff.QuadPart / 10000000ULL; // Convert to seconds
        
        if (seconds > 0) {
            bytesPerSecond = DriverContext->GlobalStats.TotalBytesProcessed / seconds;
            
            // For now, assume all traffic is egress (would need separate tracking)
            *EgressUtilization = (bytesPerSecond * 8 * 100) / DriverContext->Config.EgressBandwidth;
            *IngressUtilization = 0; // TODO: Track ingress separately
            
            // Cap at 100%
            if (*EgressUtilization > 100) *EgressUtilization = 100;
            if (*IngressUtilization > 100) *IngressUtilization = 100;
        } else {
            *EgressUtilization = 0;
            *IngressUtilization = 0;
        }
    } else {
        *EgressUtilization = 0;
        *IngressUtilization = 0;
    }

    return STATUS_SUCCESS;
}
