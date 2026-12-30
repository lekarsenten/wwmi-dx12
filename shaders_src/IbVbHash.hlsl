// IbVbHash.hlsl -- stateless WWMI character recognition by the POSITION VB hash (3dmigoto's ini `hash=`).
// Two dispatches per (ib, vb) pair (cached, deferred), separated by a UAV barrier:
//   pass 0, ONE group: max vertex index over the IB, each thread a strided subset, InterlockedMax into
//           groupshared -> vertexCount = max+1 (the vanilla vertex count, which the ini does not carry), or
//           g_vertices where the caller knows the count and it is the larger; writes the header (vbBytes, maxIdx)
//   pass 1, as many groups as the VB view needs: crc32c of the VB prefix [0 : vertexCount*stride] in
//           SLICE-byte slices, one per thread across all groups, in place through the SRV; every thread
//           writes (crc, sliceBytes), threads past the prefix write (0, 0)
// The CPU combines the slice CRCs in order (zlib's crc32_combine, Castagnoli polynomial) and chains the
// D3D11_BUFFER_DESC: crc32c_std(crc, {vbBytes, Usage=0, Bind=0x9 (VERTEX|SHADER_RESOURCE), 0,0,0}).
//
// SHORT DISPATCHES: one group over a 32 MB prefix held the GPU for hundreds of ms; a group now covers
// THREADS * SLICE bytes, so the work is spread over groups the GPU can schedule between other work.
//
// CLAMPED to the VB view's extent (g_vbExtent), so the CPU never chains a ByteWidth the buffer does not have.
//
// Out layout: [0] vbBytes (clamped)  [4] maxIdx  then per thread t at 8 + t*8: (crc32c of its slice, bytes).

ByteAddressBuffer   IB  : register(t0);   // game index buffer  [base .. base+ibBytes]
ByteAddressBuffer   VB  : register(t1);   // game position VB   [base .. base+vbExtent]
RWByteAddressBuffer Out : register(u0);

cbuffer Params : register(b0) {
    uint g_ibBytes;
    uint g_idxSize;
    uint g_vbStride;
    uint g_vbExtent;
    uint g_pass;
    uint g_vertices; // the mesh's vertex count, 0 = not known
};

#define THREADS 1024u
#define SLICE 4096u

groupshared uint gMax;

uint crc_byte(uint crc, uint b)
{
    crc ^= (b & 0xFFu);
    [unroll] for (int i = 0; i < 8; ++i)
        crc = (crc >> 1) ^ (0x82F63B78u & (uint)(-(int)(crc & 1u)));
    return crc;
}

[numthreads(1024, 1, 1)]
void main(uint tid : SV_GroupIndex, uint3 gid : SV_GroupID)
{
    if (g_pass == 0u) {
        if (tid == 0u) gMax = 0u;
        GroupMemoryBarrierWithGroupSync();

        const uint nIdx = g_ibBytes / g_idxSize;
        uint localMax = 0u;
        for (uint i = tid; i < nIdx; i += THREADS) {
            uint v;
            if (g_idxSize == 2u) {
                uint b = i * 2u;
                uint w = IB.Load(b & ~3u);
                v = (b & 2u) ? (w >> 16) : (w & 0xFFFFu);
            }
            else                 { v = IB.Load(i * 4u); }
            localMax = max(localMax, v);
        }
        InterlockedMax(gMax, localMax);
        GroupMemoryBarrierWithGroupSync();

        if (tid == 0u) {
            const uint maxIdx = gMax;
            const uint vbBytes = min(max(maxIdx + 1u, g_vertices) * g_vbStride, g_vbExtent);
            Out.Store2(0u, uint2(vbBytes, maxIdx));
        }
        return;
    }

    const uint vbBytes = Out.Load(0u);
    const uint t = gid.x * THREADS + tid;
    const uint nSlices = vbBytes / SLICE + ((vbBytes % SLICE) != 0u ? 1u : 0u);
    const uint lo = t < nSlices ? t * SLICE : vbBytes;
    const uint hi = min(lo + SLICE, vbBytes);
    uint crc = 0xFFFFFFFFu;
    uint j = lo;
    for (; j + 4u <= hi; j += 4u) {
        uint w = VB.Load(j);
        crc = crc_byte(crc, w);
        crc = crc_byte(crc, w >> 8);
        crc = crc_byte(crc, w >> 16);
        crc = crc_byte(crc, w >> 24);
    }
    if (j < hi) {
        uint w = VB.Load(j);
        uint s = 0u;
        for (; j < hi; ++j, s += 8u) crc = crc_byte(crc, w >> s);
    }

    Out.Store2(8u + t * 8u, uint2(crc ^ 0xFFFFFFFFu, hi - lo));
}
