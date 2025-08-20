//
// NetQoS Driver - Token Bucket Implementation
// High-performance bandwidth shaping with ECN marking and DSCP handling
//

#include "netqos_common.h"

//
// Token bucket constants
//
#define TOKEN_BUCKET_MIN_REFILL_INTERVAL_US 1000    // 1ms minimum refill interval
#define TOKEN_BUCKET_MAX_BURST_MS           100     // 100ms maximum burst
#define TOKENS_PER_BYTE                     8       // 8 tokens per byte (for bit-level accuracy)

//
// ECN and DSCP constants
//
#define IP_ECN_MASK                         0x03
#define IP_ECN_ECT0                         0x02
#define IP_ECN_ECT1                         0x03
#define IP_ECN_CE                           0x01
#define IP_DSCP_MASK                        0xFC
#define IP_DSCP_SHIFT                       2
#define IP_DSCP_AF41                        0x22    // High priority gaming/voice
#define IP_DSCP_AF11                        0x0A    // Low priority bulk

//
// Initialize token bucket
//
NTSTATUS
NetQoSInitializeTokenBucket(
    _Out_ PNETQOS_TOKEN_BUCKET Bucket,
    _In_ UINT64 Rate,
    _In_ UINT64 Capacity
)
{
    if (Bucket == NULL || Rate < NETQOS_MIN_BANDWIDTH_BPS || Rate > NETQOS_MAX_BANDWIDTH_BPS) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Bucket, sizeof(NETQOS_TOKEN_BUCKET));
    
    KeInitializeSpinLock(&Bucket->Lock);
    Bucket->Rate = Rate * TOKENS_PER_BYTE;  // Convert to tokens per second
    Bucket->Capacity = Capacity * TOKENS_PER_BYTE;
    Bucket->Tokens = Bucket->Capacity;  // Start with full bucket
    
    KeQuerySystemTime(&Bucket->LastRefill);

    NetQoSDbgPrint("Initialized token bucket: rate=%llu bps, capacity=%llu bytes",
                   Rate, Capacity);

    return STATUS_SUCCESS;
}

//
// Refill token bucket based on elapsed time
//
VOID
NetQoSRefillTokenBucket(
    _Inout_ PNETQOS_TOKEN_BUCKET Bucket
)
{
    LARGE_INTEGER currentTime;
    LARGE_INTEGER timeDiff;
    UINT64 tokensToAdd;
    KIRQL oldIrql;

    KeQuerySystemTime(&currentTime);
    
    KeAcquireSpinLock(&Bucket->Lock, &oldIrql);

    //
    // Calculate time elapsed since last refill
    //
    timeDiff.QuadPart = currentTime.QuadPart - Bucket->LastRefill.QuadPart;
    
    //
    // Convert time difference to tokens
    // TimeDiff is in 100ns units, Rate is tokens per second
    //
    if (timeDiff.QuadPart > 0) {
        tokensToAdd = (Bucket->Rate * timeDiff.QuadPart) / 10000000ULL; // 10^7 = 100ns per second
        
        if (tokensToAdd > 0) {
            Bucket->Tokens += tokensToAdd;
            
            // Cap at bucket capacity
            if (Bucket->Tokens > Bucket->Capacity) {
                Bucket->Tokens = Bucket->Capacity;
            }
            
            Bucket->LastRefill = currentTime;
        }
    }

    KeReleaseSpinLock(&Bucket->Lock, oldIrql);
}

//
// Consume tokens from bucket (non-blocking)
//
BOOLEAN
NetQoSConsumeTokens(
    _Inout_ PNETQOS_TOKEN_BUCKET Bucket,
    _In_ UINT32 TokensNeeded
)
{
    KIRQL oldIrql;
    BOOLEAN success = FALSE;
    UINT64 tokensRequired = (UINT64)TokensNeeded * TOKENS_PER_BYTE;

    KeAcquireSpinLock(&Bucket->Lock, &oldIrql);

    if (Bucket->Tokens >= tokensRequired) {
        Bucket->Tokens -= tokensRequired;
        success = TRUE;
    }

    KeReleaseSpinLock(&Bucket->Lock, oldIrql);

    return success;
}

//
// Update token bucket rate
//
NTSTATUS
NetQoSUpdateTokenBucketRate(
    _Inout_ PNETQOS_TOKEN_BUCKET Bucket,
    _In_ UINT64 NewRate
)
{
    KIRQL oldIrql;

    if (NewRate < NETQOS_MIN_BANDWIDTH_BPS || NewRate > NETQOS_MAX_BANDWIDTH_BPS) {
        return STATUS_INVALID_PARAMETER;
    }

    KeAcquireSpinLock(&Bucket->Lock, &oldIrql);
    
    //
    // Refill bucket before changing rate
    //
    NetQoSRefillTokenBucket(Bucket);
    
    Bucket->Rate = NewRate * TOKENS_PER_BYTE;
    
    KeReleaseSpinLock(&Bucket->Lock, oldIrql);

    NetQoSDbgPrint("Updated token bucket rate to %llu bps", NewRate);
    return STATUS_SUCCESS;
}

//
// Get current token bucket status
//
VOID
NetQoSGetTokenBucketStatus(
    _In_ PNETQOS_TOKEN_BUCKET Bucket,
    _Out_ PUINT64 CurrentTokens,
    _Out_ PUINT64 Capacity,
    _Out_ PUINT64 Rate
)
{
    KIRQL oldIrql;

    KeAcquireSpinLock(&Bucket->Lock, &oldIrql);
    
    *CurrentTokens = Bucket->Tokens / TOKENS_PER_BYTE;
    *Capacity = Bucket->Capacity / TOKENS_PER_BYTE;
    *Rate = Bucket->Rate / TOKENS_PER_BYTE;
    
    KeReleaseSpinLock(&Bucket->Lock, oldIrql);
}

//
// Mark packet with ECN if congestion is detected
//
NTSTATUS
NetQoSMarkPacketECN(
    _Inout_ PNET_BUFFER_LIST NetBufferList
)
{
    PNET_BUFFER netBuffer;
    PUCHAR ipHeader;
    UINT32 ipHeaderLength;
    NTSTATUS status;

    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Get IP header
    //
    ipHeader = NdisGetDataBuffer(netBuffer, 20, NULL, 1, 0);
    if (ipHeader == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // Check IP version
    //
    UINT8 version = (ipHeader[0] >> 4) & 0x0F;
    
    if (version == 4) {
        //
        // IPv4: ECN is in ToS field (byte 1, bits 0-1)
        //
        UINT8 tos = ipHeader[1];
        UINT8 ecn = tos & IP_ECN_MASK;
        
        // Only mark if packet is ECN-capable (ECT0 or ECT1)
        if (ecn == IP_ECN_ECT0 || ecn == IP_ECN_ECT1) {
            ipHeader[1] = (tos & ~IP_ECN_MASK) | IP_ECN_CE;
            
            // Recalculate IPv4 checksum
            NetQoSRecalculateIPv4Checksum(ipHeader);
            
            NetQoSDbgPrint("Marked IPv4 packet with ECN CE");
            return STATUS_SUCCESS;
        }
    } else if (version == 6) {
        //
        // IPv6: ECN is in Traffic Class field (bits 4-5 of byte 1)
        //
        UINT8 trafficClass = ((ipHeader[0] & 0x0F) << 4) | ((ipHeader[1] & 0xF0) >> 4);
        UINT8 ecn = trafficClass & IP_ECN_MASK;
        
        // Only mark if packet is ECN-capable
        if (ecn == IP_ECN_ECT0 || ecn == IP_ECN_ECT1) {
            trafficClass = (trafficClass & ~IP_ECN_MASK) | IP_ECN_CE;
            
            // Update IPv6 header
            ipHeader[0] = (ipHeader[0] & 0xF0) | ((trafficClass & 0xF0) >> 4);
            ipHeader[1] = (ipHeader[1] & 0x0F) | ((trafficClass & 0x0F) << 4);
            
            NetQoSDbgPrint("Marked IPv6 packet with ECN CE");
            return STATUS_SUCCESS;
        }
    }

    return STATUS_NOT_SUPPORTED;
}

//
// Set DSCP marking on packet
//
NTSTATUS
NetQoSSetPacketDSCP(
    _Inout_ PNET_BUFFER_LIST NetBufferList,
    _In_ UINT8 DscpValue
)
{
    PNET_BUFFER netBuffer;
    PUCHAR ipHeader;
    NTSTATUS status;

    netBuffer = NET_BUFFER_LIST_FIRST_NB(NetBufferList);
    if (netBuffer == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    //
    // Get IP header
    //
    ipHeader = NdisGetDataBuffer(netBuffer, 20, NULL, 1, 0);
    if (ipHeader == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    //
    // Check IP version
    //
    UINT8 version = (ipHeader[0] >> 4) & 0x0F;
    
    if (version == 4) {
        //
        // IPv4: DSCP is in ToS field (byte 1, bits 2-7)
        //
        UINT8 tos = ipHeader[1];
        ipHeader[1] = (tos & ~IP_DSCP_MASK) | (DscpValue << IP_DSCP_SHIFT);
        
        // Recalculate IPv4 checksum
        NetQoSRecalculateIPv4Checksum(ipHeader);
        
        NetQoSDbgPrint("Set IPv4 DSCP to %u", DscpValue);
        return STATUS_SUCCESS;
    } else if (version == 6) {
        //
        // IPv6: DSCP is in Traffic Class field
        //
        UINT8 trafficClass = ((ipHeader[0] & 0x0F) << 4) | ((ipHeader[1] & 0xF0) >> 4);
        trafficClass = (trafficClass & ~IP_DSCP_MASK) | (DscpValue << IP_DSCP_SHIFT);
        
        // Update IPv6 header
        ipHeader[0] = (ipHeader[0] & 0xF0) | ((trafficClass & 0xF0) >> 4);
        ipHeader[1] = (ipHeader[1] & 0x0F) | ((trafficClass & 0x0F) << 4);
        
        NetQoSDbgPrint("Set IPv6 DSCP to %u", DscpValue);
        return STATUS_SUCCESS;
    }

    return STATUS_NOT_SUPPORTED;
}

//
// Recalculate IPv4 header checksum
//
VOID
NetQoSRecalculateIPv4Checksum(
    _Inout_ PUCHAR IpHeader
)
{
    UINT32 checksum = 0;
    UINT16 *header = (UINT16*)IpHeader;
    UINT8 headerLength = (IpHeader[0] & 0x0F) * 4; // IHL in 32-bit words
    
    // Clear existing checksum
    header[5] = 0;
    
    // Calculate checksum
    for (UINT32 i = 0; i < headerLength / 2; i++) {
        checksum += RtlUshortByteSwap(header[i]);
    }
    
    // Add carry
    while (checksum >> 16) {
        checksum = (checksum & 0xFFFF) + (checksum >> 16);
    }
    
    // One's complement
    checksum = ~checksum;
    
    header[5] = RtlUshortByteSwap((UINT16)checksum);
}

//
// Apply bandwidth shaping to packet
//
NETQOS_SHAPING_ACTION
NetQoSApplyBandwidthShaping(
    _In_ PNETQOS_DRIVER_CONTEXT DriverContext,
    _Inout_ PNET_BUFFER_LIST NetBufferList,
    _In_ BOOLEAN IsIngress,
    _In_ UINT32 PacketSize
)
{
    PNETQOS_TOKEN_BUCKET bucket;
    BOOLEAN hasTokens;
    NETQOS_SHAPING_ACTION action = NETQOS_ACTION_FORWARD;

    //
    // Select appropriate bucket
    //
    bucket = IsIngress ? &DriverContext->IngressBucket : &DriverContext->EgressBucket;

    //
    // Refill bucket first
    //
    NetQoSRefillTokenBucket(bucket);

    //
    // Try to consume tokens
    //
    hasTokens = NetQoSConsumeTokens(bucket, PacketSize);

    if (!hasTokens) {
        //
        // No tokens available - apply congestion control
        //
        if (DriverContext->Config.EcnEnabled) {
            NTSTATUS status = NetQoSMarkPacketECN(NetBufferList);
            if (NT_SUCCESS(status)) {
                //
                // Successfully marked with ECN, forward the packet
                //
                action = NETQOS_ACTION_FORWARD;
                NetQoSDbgPrint("Applied ECN marking due to token bucket limit");
            } else {
                //
                // Cannot mark with ECN, drop the packet
                //
                action = NETQOS_ACTION_DROP;
                NetQoSDbgPrint("Dropping packet due to token bucket limit (no ECN)");
            }
        } else {
            //
            // ECN disabled, drop the packet
            //
            action = NETQOS_ACTION_DROP;
            NetQoSDbgPrint("Dropping packet due to token bucket limit");
        }
    } else {
        //
        // Tokens available, forward the packet
        //
        action = NETQOS_ACTION_FORWARD;
    }

    return action;
}

//
// Apply DSCP-based priority marking
//
NTSTATUS
NetQoSApplyPriorityMarking(
    _Inout_ PNET_BUFFER_LIST NetBufferList,
    _In_ UINT8 Priority
)
{
    UINT8 dscpValue;

    //
    // Map priority to DSCP value
    //
    switch (Priority) {
    case 0: // Bulk/background traffic
        dscpValue = IP_DSCP_AF11 >> IP_DSCP_SHIFT;
        break;
    case 1: // High priority gaming/voice
        dscpValue = IP_DSCP_AF41 >> IP_DSCP_SHIFT;
        break;
    default:
        return STATUS_SUCCESS; // No marking needed
    }

    return NetQoSSetPacketDSCP(NetBufferList, dscpValue);
}

//
// Calculate overhead for different link types
//
UINT32
NetQoSCalculateOverhead(
    _In_ UINT32 BasePacketSize,
    _In_ NETQOS_LINK_TYPE LinkType
)
{
    UINT32 overhead = 0;

    switch (LinkType) {
    case NETQOS_LINK_ETHERNET:
        // Ethernet: 14-byte header + 4-byte FCS + 12-byte IFG + 8-byte preamble
        overhead = 38;
        break;
        
    case NETQOS_LINK_WIFI:
        // Wi-Fi: Variable overhead based on frame type, assume worst case
        // 802.11 header + SNAP + FCS + ACK + IFS
        overhead = 50;
        break;
        
    case NETQOS_LINK_PPP:
        // PPP: 2-4 byte header + 2-4 byte FCS
        overhead = 8;
        break;
        
    case NETQOS_LINK_VLAN:
        // VLAN: Additional 4 bytes for VLAN tag
        overhead = 42; // Ethernet + VLAN
        break;
        
    default:
        overhead = 18; // Default Ethernet overhead
        break;
    }

    return BasePacketSize + overhead;
}

//
// Batch token consumption for multiple packets
//
UINT32
NetQoSBatchConsumeTokens(
    _Inout_ PNETQOS_TOKEN_BUCKET Bucket,
    _In_reads_(PacketCount) PUINT32 PacketSizes,
    _Out_writes_(PacketCount) PBOOLEAN Results,
    _In_ UINT32 PacketCount
)
{
    KIRQL oldIrql;
    UINT32 successCount = 0;
    UINT64 totalTokensNeeded = 0;

    //
    // Calculate total tokens needed
    //
    for (UINT32 i = 0; i < PacketCount; i++) {
        totalTokensNeeded += (UINT64)PacketSizes[i] * TOKENS_PER_BYTE;
    }

    KeAcquireSpinLock(&Bucket->Lock, &oldIrql);

    if (Bucket->Tokens >= totalTokensNeeded) {
        //
        // All packets can be processed
        //
        Bucket->Tokens -= totalTokensNeeded;
        for (UINT32 i = 0; i < PacketCount; i++) {
            Results[i] = TRUE;
        }
        successCount = PacketCount;
    } else {
        //
        // Process packets individually until tokens run out
        //
        for (UINT32 i = 0; i < PacketCount; i++) {
            UINT64 tokensNeeded = (UINT64)PacketSizes[i] * TOKENS_PER_BYTE;
            if (Bucket->Tokens >= tokensNeeded) {
                Bucket->Tokens -= tokensNeeded;
                Results[i] = TRUE;
                successCount++;
            } else {
                Results[i] = FALSE;
            }
        }
    }

    KeReleaseSpinLock(&Bucket->Lock, oldIrql);

    return successCount;
}
