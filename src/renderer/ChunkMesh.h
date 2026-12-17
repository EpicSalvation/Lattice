#pragma once

#include <bgfx/bgfx.h>
#include <cstdint>
#include <vector>

#include "renderer/ChunkMeshData.h"   // MeshVertex
#include "world/Chunk.h"

struct ReadyMesh;   // renderer/RemeshScheduler.h (kept out of this header: it pulls in <thread>)

// GPU-resident mesh for a single chunk: one static vertex buffer + one static
// index buffer, built once when the chunk loads and destroyed when it unloads.
// The vertex data is produced headlessly by buildChunkMeshData (see
// ChunkMeshData.h); this wrapper only owns the bgfx handles. Geometry is in
// chunk-local space — the renderer applies the chunk's world origin as a
// floating-origin model transform at submit time (BgfxRenderer::renderChunk).
class ChunkMesh {
public:
    ChunkMesh() = default;

    // Builds and uploads the mesh for chunk. An empty chunk yields an empty mesh
    // (no buffers, empty() == true). The geometry is split into an opaque batch
    // and a translucent batch (e.g. water) sharing one vertex buffer; either may
    // be empty. Requires VoxelVertex::layout to be initialized (done by
    // BgfxRenderer::initialize).
    //
    // voxelSizeM is the layer's voxel edge length in meters; it scales textured
    // tile-repeat UVs so a material tiles at a fixed world density regardless of
    // voxel size (M15 T5). The default 1.0 matches the single-scale callers; a
    // composite/immutable layer passes its own voxelSizeM (the same value it hands
    // BgfxRenderer::renderChunk).
    static ChunkMesh build(const Chunk& chunk, double voxelSizeM = 1.0);

    // Creates the GPU buffers for a mesh that RemeshScheduler built on a worker thread.
    // MAIN THREAD ONLY (bgfx resource creation). This is the upload half of build(); both
    // go through the same code so a background-built mesh is identical to a synchronous one.
    // The caller must check ReadyMesh::revision against the chunk's current revision first
    // (RemeshScheduler::drain does), and destroy() the mesh it replaces.
    static ChunkMesh upload(const ReadyMesh& ready);

    void destroy();
    bool empty() const { return opaqueCount_ == 0 && translucentCount_ == 0; }

    bgfx::VertexBufferHandle vbh()              const { return vbh_; }
    bgfx::IndexBufferHandle  opaqueIbh()        const { return opaqueIbh_; }
    bgfx::IndexBufferHandle  translucentIbh()   const { return translucentIbh_; }
    uint32_t                 opaqueCount()      const { return opaqueCount_; }
    uint32_t                 translucentCount() const { return translucentCount_; }

    // Chunk edge length in voxels (chunk.size()), captured at build time. The mesh
    // geometry spans [0, sizeVoxels] in chunk-local units, so the renderer derives
    // its frustum-culling bounding sphere from this authoritative value rather than
    // a caller-supplied extent that can be forgotten or mismatched.
    int sizeVoxels() const { return sizeVoxels_; }

private:
    // The single place chunk geometry becomes bgfx buffers; shared by build() and
    // upload() so a background-built mesh is byte-identical to a synchronous one.
    static ChunkMesh uploadBuffers(int sizeVoxels, const std::vector<MeshVertex>& verts,
                                   const std::vector<uint32_t>& opaqueIdx,
                                   const std::vector<uint32_t>& translucentIdx);

    bgfx::VertexBufferHandle vbh_            = BGFX_INVALID_HANDLE;
    bgfx::IndexBufferHandle  opaqueIbh_      = BGFX_INVALID_HANDLE;
    bgfx::IndexBufferHandle  translucentIbh_ = BGFX_INVALID_HANDLE;
    uint32_t                 opaqueCount_      = 0;
    uint32_t                 translucentCount_ = 0;
    int                      sizeVoxels_       = 0;
};
