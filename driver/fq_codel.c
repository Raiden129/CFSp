//
// NetQoS Driver - FQ-CoDel Implementation (RFC8290)
// Fair Queueing with Controlled Delay Active Queue Management
//

#include "netqos_common.h"

//
// CoDel constants (from RFC8290)
//
#define CODEL_TARGET_DEFAULT_US     5000        // 5ms target delay
#define CODEL_INTERVAL_DEFAULT_US   100000      // 100ms interval
#define CODEL_MAX_COUNT             16          // Maximum drop count

//
// Convert microseconds to system time units (100ns)
//
#define US_TO_SYSTEM_TIME(us) ((LONGLONG)(us) * 10)

//
// Forward declarations
//
BOOLEAN NetQoSCoDelShouldDropInternal(
    _In_ PNETQOS_FLOW Flow,
    _In_ LARGE_INTEGER SojournTime,
    _In_ LARGE_INTEGER CurrentTime,
    _In_ UINT32 Target,
    _In_ UINT32 Interval
);

LARGE_INTEGER NetQoSControlLaw(
    _In_ LARGE_INTEGER DropNext,
    _In_ UINT32 Count,
    _In_ UINT32 Interval
);

//
// Calculate packet size including overhead
//
UINT32
NetQoSCalculatePacketSize(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    UINT32 totalSize = 0;
    PNET_BUFFER netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);

    while (netBuffer != NULL) {
        totalSize += NET_BUFFER_DATA_LENGTH(netBuffer);
        netBuffer = NET_BUFFER_NEXT_NB(netBuffer);
    }

    // Add basic Ethernet overhead (14 bytes header + 4 bytes FCS)
    totalSize += 18;

    // Add minimum inter-frame gap (12 bytes for Ethernet)
    totalSize += 12;

    return totalSize;
}

//
// Enqueue packet in flow queue
//
NTSTATUS
NetQoSEnqueuePacket(
    _In_ PNETQOS_FLOW Flow,
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    PNETQOS_PACKET packet;
    LARGE_INTEGER currentTime;
    UINT32 packetSize;

    KeQuerySystemTime(&currentTime);
    
    //
    // Check queue limit
    //
    if (Flow->QueueLength >= Flow->QueueLimit) {
        NetQoSDbgPrint("Queue limit exceeded for flow, dropping packet");
        Flow->Stats.PacketsDropped++;
        Flow->Stats.BytesDropped += NetQoSCalculatePacketSize(NetBufferList);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // Allocate packet descriptor
    //
    packet = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(NETQOS_PACKET),
        NETQOS_TAG_PACKET);

    if (packet == NULL) {
        NetQoSDbgPrint("Failed to allocate packet descriptor");
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // Initialize packet descriptor
    //
    packet->NetBufferList = NetBufferList;
    packet->EnqueueTime = currentTime;
    packet->PacketSize = NetQoSCalculatePacketSize(NetBufferList);
    packet->Priority = NetQoSExtractDscpPriority(NetBufferList);

    //
    // Add to flow queue
    //
    InsertTailList(&Flow->PacketQueue, &packet->ListEntry);
    Flow->QueueLength++;
    
    //
    // Update statistics
    //
    Flow->Stats.PacketsEnqueued++;
    Flow->Stats.BytesEnqueued += packet->PacketSize;
    if (Flow->QueueLength > Flow->Stats.MaxQueueDepth) {
        Flow->Stats.MaxQueueDepth = Flow->QueueLength;
    }
    Flow->Stats.CurrentQueueDepth = Flow->QueueLength;
    Flow->LastActivity = currentTime;

    //
    // Apply ACK filtering if enabled and queue is getting full
    //
    extern NETQOS_DRIVER_CONTEXT g_DriverContext;
    if (g_DriverContext.Config.CakeAckFilter && Flow->QueueLength > (Flow->QueueLimit / 2)) {
        UINT32 acksFiltered = NetQoSFilterTcpAcks(Flow);
        if (acksFiltered > 0) {
            NetQoSDbgPrint("Filtered %u redundant TCP ACKs from flow", acksFiltered);
        }
    }

    NetQoSDbgPrint("Enqueued packet: size=%u, queue_depth=%u", 
                   packet->PacketSize, Flow->QueueLength);

    return STATUS_SUCCESS;
}

//
// Dequeue packet from flow queue with CoDel AQM
//
PNET_BUFFER_LIST
NetQoSDequeuePacket(
    _In_ PNETQOS_FLOW Flow
)
{
    PLIST_ENTRY entry;
    PNETQOS_PACKET packet;
    PNET_BUFFER_LIST netBufferList;
    LARGE_INTEGER currentTime;
    LARGE_INTEGER sojournTime;
    BOOLEAN shouldDrop;

    if (IsListEmpty(&Flow->PacketQueue)) {
        return NULL;
    }

    KeQuerySystemTime(&currentTime);

    //
    // Get the first packet
    //
    entry = RemoveHeadList(&Flow->PacketQueue);
    packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
    Flow->QueueLength--;

    //
    // Calculate sojourn time
    //
    sojournTime.QuadPart = currentTime.QuadPart - packet->EnqueueTime.QuadPart;
    Flow->Stats.SojournTime = sojournTime;

    //
    // Apply COBALT algorithm (CoDel + BLUE)
    //
    shouldDrop = NetQoSCobaltShouldDrop(Flow, sojournTime, FALSE); // TODO: detect Wi-Fi

    if (shouldDrop && Flow->QueueLength > 1) {
        //
        // Drop this packet and try the next one
        //
        NetQoSDbgPrint("CoDel dropping packet: sojourn=%lld us", 
                       sojournTime.QuadPart / 10);
        
        Flow->Stats.PacketsDropped++;
        Flow->Stats.BytesDropped += packet->PacketSize;
        
        if (packet->NetBufferList != NULL) {
            FwpsFreeCloneNetBufferList(packet->NetBufferList, 0);
        }
        ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);

        // Recursively try the next packet
        return NetQoSDequeuePacket(Flow);
    }

    //
    // Update statistics for successful dequeue
    //
    netBufferList = packet->NetBufferList;
    Flow->Stats.PacketsDequeued++;
    Flow->Stats.BytesDequeued += packet->PacketSize;
    Flow->Stats.CurrentQueueDepth = Flow->QueueLength;
    Flow->LastActivity = currentTime;

    NetQoSDbgPrint("Dequeued packet: size=%u, sojourn=%lld us, queue_depth=%u",
                   packet->PacketSize, sojournTime.QuadPart / 10, Flow->QueueLength);

    ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
    return netBufferList;
}

//
// CoDel algorithm implementation (RFC8290) - Fixed to use CobaltState
//
BOOLEAN
NetQoSCoDelShouldDrop(
    _In_ PNETQOS_FLOW Flow,
    _In_ LARGE_INTEGER SojournTime
)
{
    LARGE_INTEGER currentTime;
    KeQuerySystemTime(&currentTime);

    return NetQoSCoDelShouldDropInternal(
        Flow,
        SojournTime,
        currentTime,
        CODEL_TARGET_DEFAULT_US,
        CODEL_INTERVAL_DEFAULT_US);
}

//
// Internal CoDel implementation with configurable parameters - Fixed to use CobaltState
//
BOOLEAN
NetQoSCoDelShouldDropInternal(
    _In_ PNETQOS_FLOW Flow,
    _In_ LARGE_INTEGER SojournTime,
    _In_ LARGE_INTEGER CurrentTime,
    _In_ UINT32 Target,
    _In_ UINT32 Interval
)
{
    PNETQOS_COBALT_STATE codel = &Flow->CobaltState;
    LARGE_INTEGER targetTime = {.QuadPart = US_TO_SYSTEM_TIME(Target)};
    BOOLEAN drop = FALSE;

    if (SojournTime.QuadPart < targetTime.QuadPart) {
        //
        // Sojourn time is below target - no drop
        //
        codel->FirstAboveTime.QuadPart = 0;
    } else {
        if (codel->FirstAboveTime.QuadPart == 0) {
            //
            // First time sojourn exceeds target
            //
            codel->FirstAboveTime = CurrentTime;
        } else {
            LARGE_INTEGER timeDiff;
            timeDiff.QuadPart = CurrentTime.QuadPart - codel->FirstAboveTime.QuadPart;
            
            if (timeDiff.QuadPart >= US_TO_SYSTEM_TIME(Interval)) {
                //
                // Sojourn has been above target for more than interval
                //
                drop = TRUE;
            }
        }
    }

    if (codel->Dropping) {
        if (!drop) {
            //
            // Exit dropping state
            //
            codel->Dropping = FALSE;
            NetQoSDbgPrint("CoDel: Exiting dropping state");
        } else if (CurrentTime.QuadPart >= codel->DropNext.QuadPart) {
            //
            // Time for next drop
            //
            codel->Count++;
            if (codel->Count > CODEL_MAX_COUNT) {
                codel->Count = CODEL_MAX_COUNT;
            }
            
            codel->DropNext = NetQoSControlLaw(codel->DropNext, codel->Count, Interval);
            drop = TRUE;
            
            NetQoSDbgPrint("CoDel: Dropping packet, count=%u", codel->Count);
        }
    } else if (drop) {
        //
        // Enter dropping state
        //
        codel->Dropping = TRUE;
        codel->Count = 1;
        codel->DropNext = NetQoSControlLaw(CurrentTime, codel->Count, Interval);
        
        NetQoSDbgPrint("CoDel: Entering dropping state");
    }

    return drop;
}

//
// CoDel control law for calculating next drop time
//
LARGE_INTEGER
NetQoSControlLaw(
    _In_ LARGE_INTEGER DropNext,
    _In_ UINT32 Count,
    _In_ UINT32 Interval
)
{
    LARGE_INTEGER nextDrop;
    UINT64 delta;

    //
    // Calculate time until next drop: interval / sqrt(count)
    // Use integer square root approximation for kernel mode
    //
    UINT32 sqrtCount = 1;
    UINT32 temp = Count;
    
    while (temp > 1) {
        sqrtCount++;
        temp = temp / 4; // Rough approximation
    }

    delta = US_TO_SYSTEM_TIME(Interval) / sqrtCount;
    nextDrop.QuadPart = DropNext.QuadPart + delta;

    return nextDrop;
}

//
// Fair Queueing scheduler using Deficit Round Robin (DRR)
//
PNET_BUFFER_LIST
NetQoSFairQueueScheduler(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _Out_ PNETQOS_FLOW* SelectedFlow
)
{
    static UINT32 lastBucket = 0;
    UINT32 packetsChecked = 0;
    UINT32 maxPacketsToCheck = NETQOS_BATCH_SIZE * 4; // Limit search to avoid long delays

    *SelectedFlow = NULL;

    //
    // Round-robin through hash buckets starting from where we left off
    //
    for (UINT32 i = 0; i < NETQOS_HASH_BUCKETS && packetsChecked < maxPacketsToCheck; i++) {
        UINT32 bucket = (lastBucket + i) % NETQOS_HASH_BUCKETS;
        KIRQL oldIrql;
        
        KeAcquireSpinLock(&DriverContext->HashTableLock[bucket], &oldIrql);

        //
        // Check all ways in this bucket
        //
        for (UINT32 way = 0; way < NETQOS_HASH_WAYS; way++) {
            ULONG index = bucket * NETQOS_HASH_WAYS + way;
            PLIST_ENTRY entry = DriverContext->FlowHashTable[index].Flink;

            while (entry != &DriverContext->FlowHashTable[index]) {
                PNETQOS_FLOW flow = CONTAINING_RECORD(entry, NETQOS_FLOW, ListEntry);
                entry = entry->Flink;
                packetsChecked++;

                //
                // Skip empty flows
                //
                if (IsListEmpty(&flow->PacketQueue)) {
                    continue;
                }

                //
                // DRR scheduling: check if flow has enough deficit
                //
                if (flow->Deficit <= 0) {
                    flow->Deficit += flow->Quantum;
                }

                if (flow->Deficit > 0) {
                    PNET_BUFFER_LIST nbl = NetQoSDequeuePacket(flow);
                    if (nbl != NULL) {
                        UINT32 packetSize = NetQoSCalculatePacketSize(nbl);
                        flow->Deficit -= packetSize;
                        *SelectedFlow = flow;
                        lastBucket = bucket;
                        
                        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
                        return nbl;
                    }
                }

                if (packetsChecked >= maxPacketsToCheck) {
                    break;
                }
            }
            
            if (packetsChecked >= maxPacketsToCheck) {
                break;
            }
        }

        KeReleaseSpinLock(&DriverContext->HashTableLock[bucket], oldIrql);
    }

    lastBucket = (lastBucket + 1) % NETQOS_HASH_BUCKETS;
    return NULL;
}

//
// Bulk dequeue multiple packets for batch processing
//
UINT32
NetQoSBulkDequeue(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _Out_writes_(MaxPackets) PNET_BUFFER_LIST* PacketArray,
    _Out_writes_(MaxPackets) PNETQOS_FLOW* FlowArray,
    _In_ UINT32 MaxPackets
)
{
    UINT32 packetCount = 0;

    while (packetCount < MaxPackets) {
        PNETQOS_FLOW flow;
        PNET_BUFFER_LIST nbl = NetQoSFairQueueScheduler(DriverContext, &flow);
        
        if (nbl == NULL) {
            break; // No more packets available
        }

        PacketArray[packetCount] = nbl;
        FlowArray[packetCount] = flow;
        packetCount++;
    }

    return packetCount;
}

//
// Extract DSCP priority from packet
//
UINT8
NetQoSExtractDscpPriority(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    PNET_BUFFER netBuffer;
    PUCHAR ipHeader;
    UINT8 dscp = 0;
    UINT8 priority = 0;

    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return 0;
    }

    // Get IP header
    ipHeader = NdisGetDataBuffer(netBuffer, 20, NULL, 1, 0);
    if (ipHeader == NULL) {
        return 0;
    }

    // Check IP version
    UINT8 version = (ipHeader[0] >> 4) & 0x0F;
    
    if (version == 4) {
        // IPv4: DSCP is in ToS field (byte 1, bits 2-7)
        UINT8 tos = ipHeader[1];
        dscp = (tos & 0xFC) >> 2;  // Upper 6 bits
    } else if (version == 6) {
        // IPv6: DSCP is in Traffic Class field
        UINT8 trafficClass = ((ipHeader[0] & 0x0F) << 4) | ((ipHeader[1] & 0xF0) >> 4);
        dscp = (trafficClass & 0xFC) >> 2;  // Upper 6 bits
    }

    // Map DSCP to priority (0-7)
    // High priority: EF (46), AF41 (34), AF31 (26), AF21 (18), AF11 (10)
    // Medium priority: AF42 (36), AF32 (28), AF22 (20), AF12 (12)
    // Low priority: Default (0), CS1 (8)
    
    if (dscp == 46) {           // EF - Expedited Forwarding (VoIP)
        priority = 7;
    } else if (dscp >= 34 && dscp <= 38) {  // AF4x - Class 4 (Interactive video)
        priority = 6;
    } else if (dscp >= 26 && dscp <= 30) {  // AF3x - Class 3 (Multimedia streaming)
        priority = 5;
    } else if (dscp >= 18 && dscp <= 22) {  // AF2x - Class 2 (High throughput data)
        priority = 4;
    } else if (dscp >= 10 && dscp <= 14) {  // AF1x - Class 1 (Low priority data)
        priority = 3;
    } else if (dscp == 8) {     // CS1 - Background
        priority = 1;
    } else {                    // Default and others
        priority = 2;
    }

    return priority;
}

//
// Check if packet is a pure TCP ACK (for ACK filtering)
//
BOOLEAN
NetQoSIsPureTcpAck(
    _In_ PNET_BUFFER_LIST NetBufferList
)
{
    PNET_BUFFER netBuffer;
    PUCHAR packetData;
    UINT32 packetLength;
    UINT32 ipHeaderLength;
    PUCHAR tcpHeader;
    UINT16 tcpHeaderLength;
    
    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return FALSE;
    }
    
    packetLength = NET_BUFFER_DATA_LENGTH(netBuffer);
    packetData = NdisGetDataBuffer(netBuffer, packetLength, NULL, 1, 0);
    
    if (packetData == NULL || packetLength < 40) { // Minimum IPv4 + TCP header
        return FALSE;
    }
    
    // Check if it's TCP
    UINT8 version = (packetData[0] >> 4) & 0x0F;
    UINT8 protocol;
    
    if (version == 4) {
        if (packetLength < 20) return FALSE;
        ipHeaderLength = (packetData[0] & 0x0F) * 4;
        protocol = packetData[9];
    } else if (version == 6) {
        if (packetLength < 40) return FALSE;
        ipHeaderLength = 40; // Basic IPv6 header
        protocol = packetData[6];
    } else {
        return FALSE;
    }
    
    if (protocol != IPPROTO_TCP) {
        return FALSE;
    }
    
    if (packetLength < ipHeaderLength + 20) { // Need TCP header
        return FALSE;
    }
    
    tcpHeader = packetData + ipHeaderLength;
    tcpHeaderLength = ((tcpHeader[12] >> 4) & 0x0F) * 4;
    
    // Check if it's a pure ACK (no data payload)
    UINT32 totalHeaderLength = ipHeaderLength + tcpHeaderLength;
    if (packetLength <= totalHeaderLength) {
        // Check TCP flags - must have ACK flag set and no data flags
        UINT8 tcpFlags = tcpHeader[13];
        BOOLEAN isAck = (tcpFlags & 0x10) != 0;  // ACK flag
        BOOLEAN isPush = (tcpFlags & 0x08) != 0; // PSH flag
        BOOLEAN isFin = (tcpFlags & 0x01) != 0;  // FIN flag
        BOOLEAN isRst = (tcpFlags & 0x04) != 0;  // RST flag
        BOOLEAN isSyn = (tcpFlags & 0x02) != 0;  // SYN flag
        
        // Pure ACK: ACK flag set, no PSH/FIN/RST/SYN
        return isAck && !isPush && !isFin && !isRst && !isSyn;
    }
    
    return FALSE;
}

//
// Apply ACK filtering to flow queue
//
UINT32
NetQoSFilterTcpAcks(
    _In_ PNETQOS_FLOW Flow
)
{
    PLIST_ENTRY entry, nextEntry;
    PNETQOS_PACKET packet, newerPacket;
    UINT32 acksFiltered = 0;
    
    if (IsListEmpty(&Flow->PacketQueue)) {
        return 0;
    }
    
    // Scan queue for redundant ACKs
    entry = Flow->PacketQueue.Flink;
    while (entry != &Flow->PacketQueue) {
        packet = CONTAINING_RECORD(entry, NETQOS_PACKET, ListEntry);
        nextEntry = entry->Flink;
        
        // Check if this is a pure TCP ACK
        if (NetQoSIsPureTcpAck(packet->NetBufferList)) {
            // Look for newer ACKs that supersede this one
            PLIST_ENTRY searchEntry = nextEntry;
            BOOLEAN canFilter = FALSE;
            
            while (searchEntry != &Flow->PacketQueue) {
                newerPacket = CONTAINING_RECORD(searchEntry, NETQOS_PACKET, ListEntry);
                
                if (NetQoSIsPureTcpAck(newerPacket->NetBufferList)) {
                    // Check if the newer ACK acknowledges more data
                    // This is a simplified check - production would parse TCP sequence numbers
                    if (newerPacket->EnqueueTime.QuadPart > packet->EnqueueTime.QuadPart) {
                        canFilter = TRUE;
                        break;
                    }
                }
                
                searchEntry = searchEntry->Flink;
            }
            
            // Remove the redundant ACK
            if (canFilter) {
                RemoveEntryList(entry);
                Flow->QueueLength--;
                
                if (packet->NetBufferList) {
                    FwpsFreeCloneNetBufferList(packet->NetBufferList, 0);
                }
                ExFreePoolWithTag(packet, NETQOS_TAG_PACKET);
                
                acksFiltered++;
                Flow->Stats.PacketsDropped++; // Count as dropped for stats
            }
        }
        
        entry = nextEntry;
    }
    
    return acksFiltered;
}

//
// Update flow statistics
//
VOID
NetQoSUpdateFlowStats(
    _In_ PNETQOS_FLOW Flow,
    _In_ UINT32 PacketSize,
    _In_ BOOLEAN Dropped
)
{
    if (Dropped) {
        Flow->Stats.PacketsDropped++;
        Flow->Stats.BytesDropped += PacketSize;
    } else {
        Flow->Stats.PacketsDequeued++;
        Flow->Stats.BytesDequeued += PacketSize;
        
        // Update CAKE isolation if enabled
        NetQoSUpdateCakeIsolation(Flow, PacketSize);
    }

    Flow->Stats.CurrentQueueDepth = Flow->QueueLength;
    KeQuerySystemTime(&Flow->Stats.LastActivity);
}
