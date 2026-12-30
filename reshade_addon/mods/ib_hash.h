#pragma once
// ib_hash.h -- IB-hash character recognition: a GPU crc32c of the vertex data the index buffer reaches,
// chained on the CPU with the synthesized D3D11_BUFFER_DESC to reproduce 3dmigoto's ini `hash=`. One
// dispatch per present, recorded into the present pass's list (its submit and fence are the frame's), the
// result cached per buffer until the buffer dies or its region is written over.
#include <d3d12.h>
#include <cstdint>
#ifdef WWMI_DEBUG
#include <string>
#endif

namespace IbHash {
bool Init(ID3D12Device* dev); // lazy; safe to call repeatedly
// grow: ib_bytes is only what this draw reaches; the draws of one mesh share a take that widens. vertices: the hash is
// the one over that many vertices, all the mesh has. Neither: ib_bytes is the mesh's declared extent and the hash is the
// one over exactly that extent. 0 while pending.
uint32_t Lookup(ID3D12Resource* ib_res, uint32_t ib_off, uint32_t ib_bytes, uint32_t idx_size, ID3D12Resource* vb_res,
    uint32_t vb_off, uint32_t vb_stride, bool grow = false, uint32_t vertices = 0);
// How many vertices the mesh at that address has: what a draw told first (told, 0 = this one does not say), until its
// memory is freed or rewritten; 0 = no draw has told.
uint32_t VertexCount(uint64_t vb_va, uint32_t told);
// Lookup for a small mesh, widening as Lookup's grow: queued behind every Lookup job. ib_bytes: from the index buffer's
// start to this draw's end. A vertex buffer outside a default heap is never hashed (the CPU rewrites it under the same
// address) and reads 0, as a pending one does. A first take is used at once and taken again 30 frames later; it is kept
// once two takes agree (a mesh can land after its first draw was hashed).
uint32_t LookupSmall(ID3D12Resource* ib_res, uint32_t ib_off, uint32_t ib_bytes, uint32_t idx_size,
    ID3D12Resource* vb_res, uint32_t vb_off, uint32_t vb_stride);
#ifdef WWMI_DEBUG
std::string PoisonSmall(uint64_t vb_va); // K7 smallpoison: a kept small-mesh hash made wrong and unconfirmed
#endif
void ForgetRange(uint64_t va, uint64_t bytes);
void DrainQueue(); // collects the last dispatch's result once its fence passed
bool Record(ID3D12GraphicsCommandList* cl); // records the next queued hash into cl; true = something recorded
void Submitted(ID3D12Fence* fence, uint64_t value); // the fence that completes the list Record wrote into
void NotSubmitted(); // that list was dropped: its hash is asked again at the mesh's next draw
void LogInflight(const char* why);

}
