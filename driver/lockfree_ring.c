//
// NetQoS Driver - Lock-Free Ring Buffer Implementation
// High-performance lock-free ring buffer for packet processing
//

#include "netqos_common.h"

//
// Initialize lock-free ring buffer
//
NTSTATUS
NetQoSInitializeLockFreeRing(
    _Out_ PNETQOS_LOCKFREE_RING Ring,
    _In_ UINT32 Size
)
{
    // Ensure size is power of 2 for fast modulo operations
    if ((Size & (Size - 1)) != 0) {
        return STATUS_INVALID_PARAMETER;
    }

    Ring->Head = 0;
    Ring->Tail = 0;
    Ring->Mask = Size - 1;

    // Allocate ring buffer entries
    Ring->Entries = ExAllocatePool2(
        POOL_FLAG_NON_PAGED,
        sizeof(PNETQOS_PACKET) * Size,
        NETQOS_TAG_GENERAL);

    if (Ring->Entries == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Ring->Entries, sizeof(PNETQOS_PACKET) * Size);
    return STATUS_SUCCESS;
}

//
// Cleanup lock-free ring buffer
//
VOID
NetQoSCleanupLockFreeRing(
    _In_ PNETQOS_LOCKFREE_RING Ring
)
{
    if (Ring->Entries) {
        ExFreePoolWithTag(Ring->Entries, NETQOS_TAG_GENERAL);
        Ring->Entries = NULL;
    }
}

//
// Enqueue packet to lock-free ring (single producer)
//
BOOLEAN
NetQoSRingEnqueue(
    _In_ PNETQOS_LOCKFREE_RING Ring,
    _In_ PNETQOS_PACKET Packet
)
{
    LONG head = Ring->Head;
    LONG tail = ReadLongAcquire((volatile LONG*)&Ring->Tail);

    // Check if ring is full
    if (((head + 1) & Ring->Mask) == tail) {
        return FALSE; // Ring is full
    }

    // Store packet
    Ring->Entries[head & Ring->Mask] = Packet;

    // Update head with release semantics to ensure visibility
    WriteLongRelease((volatile LONG*)&Ring->Head, (head + 1) & Ring->Mask);

    return TRUE;
}

//
// Dequeue packet from lock-free ring (single consumer)
//
PNETQOS_PACKET
NetQoSRingDequeue(
    _In_ PNETQOS_LOCKFREE_RING Ring
)
{
    LONG tail = Ring->Tail;
    LONG head = ReadLongAcquire((volatile LONG*)&Ring->Head);

    // Check if ring is empty
    if (tail == head) {
        return NULL; // Ring is empty
    }

    // Get packet
    PNETQOS_PACKET packet = Ring->Entries[tail & Ring->Mask];

    // Clear entry (not strictly necessary but good for debugging)
    Ring->Entries[tail & Ring->Mask] = NULL;

    // Update tail with release semantics
    WriteLongRelease((volatile LONG*)&Ring->Tail, (tail + 1) & Ring->Mask);

    return packet;
}

//
// Bulk dequeue multiple packets for batch processing
//
UINT32
NetQoSRingBulkDequeue(
    _In_ PNETQOS_LOCKFREE_RING Ring,
    _Out_writes_(MaxPackets) PNETQOS_PACKET* Packets,
    _In_ UINT32 MaxPackets
)
{
    LONG tail = Ring->Tail;
    LONG head = ReadLongAcquire((volatile LONG*)&Ring->Head);
    UINT32 available = (head - tail) & Ring->Mask;
    UINT32 toDequeue = min(available, MaxPackets);

    if (toDequeue == 0) {
        return 0;
    }

    // Bulk copy packets
    for (UINT32 i = 0; i < toDequeue; i++) {
        UINT32 index = (tail + i) & Ring->Mask;
        Packets[i] = Ring->Entries[index];
        Ring->Entries[index] = NULL; // Clear for debugging
    }

    // Update tail once after bulk operation
    WriteLongRelease((volatile LONG*)&Ring->Tail, (tail + toDequeue) & Ring->Mask);

    return toDequeue;
}

//
// Check if ring is empty (lock-free read)
//
BOOLEAN
NetQoSRingIsEmpty(
    _In_ PNETQOS_LOCKFREE_RING Ring
)
{
    LONG tail = ReadLongAcquire((volatile LONG*)&Ring->Tail);
    LONG head = ReadLongAcquire((volatile LONG*)&Ring->Head);
    return tail == head;
}

//
// Get number of items in ring (approximate, lock-free read)
//
UINT32
NetQoSRingCount(
    _In_ PNETQOS_LOCKFREE_RING Ring
)
{
    LONG tail = ReadLongAcquire((volatile LONG*)&Ring->Tail);
    LONG head = ReadLongAcquire((volatile LONG*)&Ring->Head);
    return (head - tail) & Ring->Mask;
}

//
// Optimized hash function using Intel CRC32 instruction if available
//
UINT32
NetQoSFastHash(
    _In_reads_bytes_(Length) PUCHAR Data,
    _In_ UINT32 Length,
    _In_ UINT32 Seed
)
{
    UINT32 hash = Seed;

#ifdef _M_X64
    // Use CRC32 instruction if available (much faster than multiplication)
    // This is a simplified version - production would check CPUID
    if (Length >= 8) {
        PUINT64 data64 = (PUINT64)Data;
        UINT32 chunks = Length / 8;
        
        for (UINT32 i = 0; i < chunks; i++) {
            // Simulate CRC32 with simple operations for compatibility
            hash ^= (UINT32)(data64[i] & 0xFFFFFFFF);
            hash ^= (UINT32)(data64[i] >> 32);
            hash = _rotl(hash, 15);
            hash *= 0x1b873593;
        }
        
        // Handle remaining bytes
        PUCHAR remaining = Data + (chunks * 8);
        UINT32 remainingLen = Length - (chunks * 8);
        for (UINT32 i = 0; i < remainingLen; i++) {
            hash ^= remaining[i];
            hash = _rotl(hash, 8);
        }
    } else
#endif
    {
        // Fallback for smaller data or non-x64
        for (UINT32 i = 0; i < Length; i++) {
            hash ^= Data[i];
            hash *= 0x1b873593;
            hash = _rotl(hash, 13);
        }
    }

    // Final avalanche
    hash ^= hash >> 16;
    hash *= 0x85ebca6b;
    hash ^= hash >> 13;
    hash *= 0xc2b2ae35;
    hash ^= hash >> 16;

    return hash;
}

//
// Fast memory comparison optimized for flow keys
//
BOOLEAN
NetQoSFastMemoryCompare(
    _In_reads_bytes_(Length) PUCHAR Data1,
    _In_reads_bytes_(Length) PUCHAR Data2,
    _In_ UINT32 Length
)
{
#ifdef _M_X64
    // Compare 8 bytes at a time on x64
    if (Length >= 8) {
        PUINT64 ptr1 = (PUINT64)Data1;
        PUINT64 ptr2 = (PUINT64)Data2;
        UINT32 chunks = Length / 8;
        
        for (UINT32 i = 0; i < chunks; i++) {
            if (ptr1[i] != ptr2[i]) {
                return FALSE;
            }
        }
        
        // Handle remaining bytes
        PUCHAR remaining1 = Data1 + (chunks * 8);
        PUCHAR remaining2 = Data2 + (chunks * 8);
        UINT32 remainingLen = Length - (chunks * 8);
        
        for (UINT32 i = 0; i < remainingLen; i++) {
            if (remaining1[i] != remaining2[i]) {
                return FALSE;
            }
        }
        
        return TRUE;
    }
#endif

    // Fallback byte-by-byte comparison
    for (UINT32 i = 0; i < Length; i++) {
        if (Data1[i] != Data2[i]) {
            return FALSE;
        }
    }
    
    return TRUE;
}

//
// Prefetch memory for improved cache performance
//
FORCEINLINE
VOID
NetQoSPrefetchMemory(
    _In_ PVOID Address
)
{
#ifdef _M_X64
    // Use prefetch instruction if available
    _mm_prefetch((char*)Address, _MM_HINT_T0);
#else
    // On other architectures, just touch the memory
    UNREFERENCED_PARAMETER(Address);
    volatile UCHAR dummy = *(PUCHAR)Address;
    UNREFERENCED_PARAMETER(dummy);
#endif
}

//
// High-performance cycle counter for latency measurement
//
FORCEINLINE
UINT64
NetQoSGetCycles(
    VOID
)
{
#ifdef _M_X64
    return __rdtsc();
#else
    LARGE_INTEGER counter;
    KeQueryPerformanceCounter(&counter);
    return counter.QuadPart;
#endif
}

//
// Convert cycles to microseconds
//
UINT64
NetQoSCyclesToMicroseconds(
    _In_ UINT64 Cycles
)
{
    static UINT64 frequency = 0;
    
    if (frequency == 0) {
        LARGE_INTEGER freq;
        KeQueryPerformanceFrequency(&freq);
        frequency = freq.QuadPart;
    }
    
    return (Cycles * 1000000) / frequency;
}
