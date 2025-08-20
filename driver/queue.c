//
// NetQoS Driver - Queue Management
// Packet queue management with priority and fairness
//

#include "netqos_common.h"

//
// Queue statistics
//
typedef struct _NETQOS_QUEUE_STATS {
    UINT64 PacketsEnqueued;
    UINT64 PacketsDequeued;
    UINT64 PacketsDropped;
    UINT64 BytesEnqueued;
    UINT64 BytesDequeued;
    UINT64 BytesDropped;
    UINT32 CurrentDepth;
    UINT32 MaxDepth;
    UINT32 Overflows;
} NETQOS_QUEUE_STATS, *PNETQOS_QUEUE_STATS;

//
// Initialize packet queue
//
VOID
NetQoSInitializePacketQueue(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return;
    }
    
    InitializeListHead(&Flow->PacketQueue);
    Flow->QueueLength = 0;
    Flow->QueueLimit = NETQOS_DEFAULT_QUEUE_LIMIT;
    
    // Initialize statistics
    RtlZeroMemory(&Flow->Stats, sizeof(Flow->Stats));
}

//
// Enqueue packet to flow queue
//
NTSTATUS
NetQoSEnqueuePacketToFlow(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNET_BUFFER_LIST NetBufferList,
    _In_ UINT32 PacketSize,
    _In_ UINT8 Priority
)
{
    if (Flow == NULL || NetBufferList == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    // Check queue limit
    if (Flow->QueueLength >= Flow->QueueLimit) {
        // Queue is full - drop packet
        Flow->Stats.PacketsDropped++;
        Flow->Stats.BytesDropped += PacketSize;
        Flow->Stats.Overflows++;
        return STATUS_QUEUE_FULL;
    }
    
    // Allocate packet descriptor
    PNETQOS_PACKET packet = (PNETQOS_PACKET)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(NETQOS_PACKET), NETQOS_TAG_PACKET);
    
    if (packet == NULL) {
        Flow->Stats.PacketsDropped++;
        Flow->Stats.BytesDropped += PacketSize;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    
    // Initialize packet descriptor
    packet->NetBufferList = NetBufferList;
    packet->PacketSize = PacketSize;
    packet->Priority = Priority;
    KeQuerySystemTime(&packet->EnqueueTime);
    
    // Enqueue packet
    InsertTailList(&Flow->PacketQueue, &packet->ListEntry);
    Flow->QueueLength++;
    
    // Update statistics
    Flow->Stats.PacketsEnqueued++;
    Flow->Stats.BytesEnqueued += PacketSize;
    Flow->Stats.CurrentQueueDepth = Flow->QueueLength;
    
    if (Flow->QueueLength > Flow->Stats.MaxQueueDepth) {
        Flow->Stats.MaxQueueDepth = Flow->QueueLength;
    }
    
    // Update flow activity
    KeQuerySystemTime(&Flow->LastActivity);
    
    return STATUS_SUCCESS;
}

//
// Dequeue packet from flow queue
//
PNET_BUFFER_LIST
NetQoSDequeuePacketFromFlow(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL || IsListEmpty(&Flow->PacketQueue)) {
        return NULL;
    }
    
    // Remove packet from queue
    PLIST_ENTRY entry = RemoveHeadList(&Flow->PacketQueue);
    PNETQOS_PACKET packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
    
    // Update queue state
    Flow->QueueLength--;
    Flow->Stats.CurrentQueueDepth = Flow->QueueLength;
    
    // Update statistics
    Flow->Stats.PacketsDequeued++;
    Flow->Stats.BytesDequeued += packet->PacketSize;
    
    // Extract net buffer list
    PNET_BUFFER_LIST netBufferList = packet->NetBufferList;
    
    // Free packet descriptor
    ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
    
    return netBufferList;
}

//
// Peek at next packet in queue (without removing)
//
PNET_BUFFER_LIST
NetQoSPeekPacketFromFlow(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL || IsListEmpty(&Flow->PacketQueue)) {
        return NULL;
    }
    
    PLIST_ENTRY entry = Flow->PacketQueue.Flink;
    PNETQOS_PACKET packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
    
    return packet->NetBufferList;
}

//
// Get queue depth
//
UINT32
NetQoSGetQueueDepth(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return 0;
    }
    
    return Flow->QueueLength;
}

//
// Set queue limit
//
NTSTATUS
NetQoSSetQueueLimit(
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 NewLimit
)
{
    if (Flow == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    
    if (NewLimit == 0 || NewLimit > NETQOS_MAX_FLOWS) {
        return STATUS_INVALID_PARAMETER;
    }
    
    Flow->QueueLimit = NewLimit;
    
    return STATUS_SUCCESS;
}

//
// Get queue statistics
//
VOID
NetQoSGetQueueStats(
    _In_ PNETQOS_FLOW Flow,
    _Out_ PNETQOS_QUEUE_STATS Stats
)
{
    if (Flow == NULL || Stats == NULL) {
        return;
    }
    
    // Copy basic statistics
    Stats->PacketsEnqueued = Flow->Stats.PacketsEnqueued;
    Stats->PacketsDequeued = Flow->Stats.PacketsDequeued;
    Stats->PacketsDropped = Flow->Stats.PacketsDropped;
    Stats->BytesEnqueued = Flow->Stats.BytesEnqueued;
    Stats->BytesDequeued = Flow->Stats.BytesDequeued;
    Stats->BytesDropped = Flow->Stats.BytesDropped;
    Stats->CurrentDepth = Flow->QueueLength;
    Stats->MaxDepth = Flow->Stats.MaxQueueDepth;
    Stats->Overflows = Flow->Stats.Overflows;
}

//
// Clear queue statistics
//
VOID
NetQoSClearQueueStats(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return;
    }
    
    RtlZeroMemory(&Flow->Stats, sizeof(Flow->Stats));
    Flow->QueueLength = 0;
}

//
// Bulk dequeue packets from flow
//
UINT32
NetQoSBulkDequeueFromFlow(
    _In_ PNETQOS_FLOW Flow,
    _Out_ PNET_BUFFER_LIST* PacketArray,
    _In_ UINT32 MaxPackets
)
{
    if (Flow == NULL || PacketArray == NULL || MaxPackets == 0) {
        return 0;
    }
    
    UINT32 packetsDequeued = 0;
    
    while (packetsDequeued < MaxPackets && !IsListEmpty(&Flow->PacketQueue)) {
        PNET_BUFFER_LIST netBufferList = NetQoSDequeuePacketFromFlow(Flow);
        if (netBufferList != NULL) {
            PacketArray[packetsDequeued] = netBufferList;
            packetsDequeued++;
        }
    }
    
    return packetsDequeued;
}

//
// Check if queue is empty
//
BOOLEAN
NetQoSIsQueueEmpty(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return TRUE;
    }
    
    return IsListEmpty(&Flow->PacketQueue);
}

//
// Check if queue is full
//
BOOLEAN
NetQoSIsQueueFull(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return TRUE;
    }
    
    return (Flow->QueueLength >= Flow->QueueLimit);
}

//
// Get queue utilization percentage
//
UINT32
NetQoSGetQueueUtilization(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL || Flow->QueueLimit == 0) {
        return 0;
    }
    
    return (UINT32)((Flow->QueueLength * 100) / Flow->QueueLimit);
}

//
// Clean up flow queue
//
VOID
NetQoSCleanupFlowQueue(
    _In_ PNETQOS_FLOW Flow
)
{
    if (Flow == NULL) {
        return;
    }
    
    // Free all packets in queue
    while (!IsListEmpty(&Flow->PacketQueue)) {
        PLIST_ENTRY entry = RemoveHeadList(&Flow->PacketQueue);
        PNETQOS_PACKET packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
        
        // Free net buffer list
        if (packet->NetBufferList) {
            FwpsDiscardClonedStreamData(packet->NetBufferList, 0, FALSE);
        }
        
        // Free packet descriptor
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
    }
    
    Flow->QueueLength = 0;
    Flow->Stats.CurrentQueueDepth = 0;
}
