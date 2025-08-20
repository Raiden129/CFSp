//
// NetQoS Driver - Hash Table Management
// 8-way set-associative hash table with LRU eviction
//

#include "netqos_common.h"

//
// Hash table statistics
//
typedef struct _NETQOS_HASH_TABLE_STATS {
    UINT64 Lookups;
    UINT64 Hits;
    UINT64 Misses;
    UINT64 Insertions;
    UINT64 Deletions;
    UINT64 Evictions;
    UINT64 Collisions;
} NETQOS_HASH_TABLE_STATS, *PNETQOS_HASH_TABLE_STATS;

static NETQOS_HASH_TABLE_STATS g_HashTableStats = {0};

//
// Find flow in hash table (8-way set-associative)
//
PNETQOS_FLOW
NetQoSFindFlowInHashTable(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW_KEY FlowKey,
    _Out_ PUINT32 BucketIndex,
    _Out_ PUINT32 WayIndex
)
{
    UINT32 hash = NetQoSHashFlowKey(FlowKey);
    UINT32 bucket = NETQOS_HASH_BUCKET(hash);
    UINT32 way = NETQOS_HASH_WAY(hash);
    
    if (BucketIndex) *BucketIndex = bucket;
    if (WayIndex) *WayIndex = way;
    
    // Update statistics
    InterlockedIncrement64((PLONG64)&g_HashTableStats.Lookups);
    
    KIRQL oldIrql;
    KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);
    
    // Check all ways in this bucket
    for (UINT32 w = 0; w < NETQOS_HASH_WAYS; w++) {
        UINT32 index = bucket * NETQOS_HASH_WAYS + w;
        PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;
        
        while (entry != &DriverContext->FlowHashTable[index]) {
            PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
            
            if (NetQoSCompareFlowKeys(&flow->Key, FlowKey)) {
                // Found the flow - move to front for LRU
                RemoveEntryList(entry);
                InsertHeadList(&DriverContext->FlowHashTable[index], entry);
                
                KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
                
                InterlockedIncrement64((PLONG64)&g_HashTableStats.Hits);
                return flow;
            }
            
            entry = entry->Flink;
        }
    }
    
    KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    
    InterlockedIncrement64((PLONG64)&g_HashTableStats.Misses);
    return NULL;
}

//
// Insert flow into hash table
//
NTSTATUS
NetQoSInsertFlowIntoHashTable(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW Flow
)
{
    UINT32 hash = NetQoSHashFlowKey(&Flow->Key);
    UINT32 bucket = NETQOS_HASH_BUCKET(hash);
    UINT32 way = NETQOS_HASH_WAY(hash);
    
    KIRQL oldIrql;
    KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);
    
    // Find the target way
    UINT32 index = bucket * NETQOS_HASH_WAYS + way;
    
    // Check if this way is empty
    if (IsListEmpty(&DriverContext->FlowHashTable[index])) {
        // Empty way - insert directly
        InsertHeadList(&DriverContext->FlowHashTable[index], &Flow->ListEntry);
        InterlockedIncrement64((PLONG64)&g_HashTableStats.Insertions);
        
        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
        return STATUS_SUCCESS;
    }
    
    // Way is occupied - need to evict or find alternative
    // For now, we'll evict the oldest flow (tail of list)
    PLIST_ENTRY oldestEntry = DriverContext->FlowHashTable[index].Blink;
    PNETQOS_FLOW oldestFlow = CONTAINING_RECORD(oldestEntry, NETQOS_FLOW, ListEntry);
    
    // Remove oldest flow
    RemoveEntryList(oldestEntry);
    oldestFlow->IsActive = FALSE;
    
    // Insert new flow at head
    InsertHeadList(&DriverContext->FlowHashTable[index], &Flow->ListEntry);
    
    InterlockedIncrement64((PLONG64)&g_HashTableStats.Insertions);
    InterlockedIncrement64((PLONG64)&g_HashTableStats.Evictions);
    
    KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    
    return STATUS_SUCCESS;
}

//
// Remove flow from hash table
//
NTSTATUS
NetQoSRemoveFlowFromHashTable(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ PNETQOS_FLOW Flow
)
{
    UINT32 hash = NetQoSHashFlowKey(&Flow->Key);
    UINT32 bucket = NETQOS_HASH_BUCKET(hash);
    UINT32 way = NETQOS_HASH_WAY(hash);
    UINT32 index = bucket * NETQOS_HASH_WAYS + way;
    
    KIRQL oldIrql;
    KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);
    
    // Remove from list
    RemoveEntryList(&Flow->ListEntry);
    Flow->IsActive = FALSE;
    
    InterlockedIncrement64((PLONG64)&g_HashTableStats.Deletions);
    
    KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    
    return STATUS_SUCCESS;
}

//
// Clean up expired flows from hash table
//
UINT32
NetQoSCleanupExpiredFlows(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _In_ UINT32 MaxFlowsToCleanup
)
{
    UINT32 flowsCleaned = 0;
    LARGE_INTEGER currentTime;
    KeQuerySystemTime(&currentTime);
    
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS && flowsCleaned < MaxFlowsToCleanup; bucket++) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);
        
        for (UINT32 way = 0; way < NETQOS_HASH_WAYS && flowsCleaned < MaxFlowsToCleanup; way++) {
            UINT32 index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;
            
            while (entry != &DriverContext->FlowHashTable[index] && flowsCleaned < MaxFlowsToCleanup) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                PLIST_ENTRY nextEntry = entry->Flink;
                
                // Check if flow has expired (no activity for 5 minutes)
                LARGE_INTEGER timeSinceLastActivity;
                timeSinceLastActivity.QuadPart = currentTime.QuadPart - flow->LastActivity.QuadPart;
                
                if (timeSinceLastActivity.QuadPart > 3000000000) { // 5 minutes in 100ns units
                    // Flow expired - remove it
                    RemoveEntryList(entry);
                    flow->IsActive = FALSE;
                    flowsCleaned++;
                    
                    InterlockedIncrement64((PLONG64)&g_HashTableStats.Deletions);
                }
                
                entry = nextEntry;
            }
        }
        
        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }
    
    return flowsCleaned;
}

//
// Get hash table statistics
//
VOID
NetQoSGetHashTableStats(
    _Out_ PNETQOS_HASH_TABLE_STATS Stats
)
{
    if (Stats) {
        RtlCopyMemory(Stats, &g_HashTableStats, sizeof(g_HashTableStats));
    }
}

//
// Reset hash table statistics
//
VOID
NetQoSResetHashTableStats(VOID)
{
    RtlZeroMemory(&g_HashTableStats, sizeof(g_HashTableStats));
}

//
// Initialize hash table
//
NTSTATUS
NetQoSInitializeHashTable(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    if (DriverContext == NULL || DriverContext->FlowHashTable == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Initialize all hash table buckets
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        KeInitializeSpinLock(&DriverContext->HashTableLock[bucket]);
        
        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            UINT32 index = bucket * NETQOS_HASH_WAYS + way;
            InitializeListHead(&DriverContext->FlowHashTable[index]);
        }
    }
    
    // Reset statistics
    NetQoSResetHashTableStats();
    
    return STATUS_SUCCESS;
}

//
// Cleanup hash table
//
VOID
NetQoSCleanupHashTable(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext
)
{
    if (DriverContext == NULL || DriverContext->FlowHashTable == NULL) {
        return;
    }
    
    // Clean up all flows in hash table
    for (UINT32 bucket = 0; bucket < NETQOS_HASH_BUCKETS; bucket++) {
        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            UINT32 index = bucket * NETQOS_HASH_WAYS + way;
            
            while (!IsListEmpty(&DriverContext->FlowHashTable[index])) {
                PLIST_ENTRY entry = RemoveHeadList(&DriverContext->FlowHashTable[index]);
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
    }
}
