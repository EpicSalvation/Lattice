#include "io/ChunkPersistence.h"

#include "world/World.h"
#include "world/ChunkCoordMath.h"

#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <fstream>
#include <map>
#include <iostream>

namespace persistence {
namespace {
bool writeFileAtomic(const std::string& path, const uint8_t* data, size_t n);  // defined below

// File format constants. Little-endian; floats are IEEE-754. This is an internal
// save format for the platforms the engine targets (all little-endian), not a
// portable interchange format — that role belongs to the M7 .vox/.vxe path.
constexpr char     kMagic[4] = {'V', 'X', 'C', 'K'};
constexpr uint32_t kVersion  = 2;

// Decode-side validation limits. These bound what a hostile or corrupt file /
// network packet can make the decoder allocate before any content is verified;
// they are far above anything the engine produces (configs use chunk sizes of
// 2–64 voxels) and do not constrain the LayerConfig API itself.
constexpr uint32_t kMaxDecodeChunkSizeVoxels = 256;
// Serialized size of one palette entry: 6 × f32 + 1 × u8.
constexpr size_t   kPaletteEntryBytes = 25;

// ── Byte writer ────────────────────────────────────────────────────────────
void putU8 (std::vector<uint8_t>& b, uint8_t v)  { b.push_back(v); }
void putU32(std::vector<uint8_t>& b, uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xff));
}
void putI32(std::vector<uint8_t>& b, int32_t v) {
    uint32_t u; std::memcpy(&u, &v, 4); putU32(b, u);
}
void putF32(std::vector<uint8_t>& b, float v) {
    uint32_t u; std::memcpy(&u, &v, 4); putU32(b, u);
}
void putF64(std::vector<uint8_t>& b, double v) {
    uint64_t u; std::memcpy(&u, &v, 8);
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>((u >> (8 * i)) & 0xff));
}

// ── Byte reader (bounds-checked; ok stays true while reads succeed) ───────────
struct Reader {
    const uint8_t* p;
    size_t         remaining;
    bool           ok = true;

    bool take(void* dst, size_t n) {
        if (!ok || remaining < n) { ok = false; return false; }
        std::memcpy(dst, p, n);
        p += n; remaining -= n;
        return true;
    }
    uint8_t  u8()  { uint8_t v = 0;  take(&v, 1); return v; }
    uint32_t u32() { uint8_t b[4]{}; take(b, 4);
        return uint32_t(b[0]) | (uint32_t(b[1]) << 8) | (uint32_t(b[2]) << 16) | (uint32_t(b[3]) << 24); }
    int32_t  i32() { uint32_t u = u32(); int32_t v; std::memcpy(&v, &u, 4); return v; }
    float    f32() { uint32_t u = u32(); float v; std::memcpy(&v, &u, 4); return v; }
    double   f64() { uint8_t b[8]{}; take(b, 8);
        uint64_t u = 0; for (int i = 0; i < 8; ++i) u |= uint64_t(b[i]) << (8 * i);
        double v; std::memcpy(&v, &u, 8); return v; }
};

bool sameMaterial(const MaterialProperties& a, const MaterialProperties& b) {
    return a.density == b.density &&
           a.structural_strength == b.structural_strength &&
           a.thermal_conductivity == b.thermal_conductivity &&
           a.porosity == b.porosity &&
           a.hardness == b.hardness &&
           a.light_emission == b.light_emission &&
           a.palette_index == b.palette_index;
}

}  // namespace

std::vector<uint8_t> encodeChunkFile(const Chunk& chunk, const WorldIdentity& id) {
    const int      n     = chunk.size();
    const size_t   count = static_cast<size_t>(n) * n * n;
    const Voxel*   vox   = chunk.data();

    // Build a palette of distinct materials and the per-voxel index stream.
    std::vector<MaterialProperties> palette;
    std::vector<uint32_t>           indices(count);
    for (size_t i = 0; i < count; ++i) {
        const MaterialProperties& m = vox[i].material;
        uint32_t idx = 0;
        bool found = false;
        for (; idx < palette.size(); ++idx)
            if (sameMaterial(palette[idx], m)) { found = true; break; }
        if (!found) { idx = static_cast<uint32_t>(palette.size()); palette.push_back(m); }
        indices[i] = idx;
    }

    std::vector<uint8_t> b;
    b.insert(b.end(), kMagic, kMagic + 4);
    putU32(b, kVersion);
    putF64(b, id.voxel_size_m);
    putU32(b, static_cast<uint32_t>(id.chunk_size_voxels));
    const ChunkCoord c = chunk.coord();
    putI32(b, c.x); putI32(b, c.y); putI32(b, c.z);

    putU32(b, static_cast<uint32_t>(palette.size()));
    for (const MaterialProperties& m : palette) {
        putF32(b, m.density);
        putF32(b, m.structural_strength);
        putF32(b, m.thermal_conductivity);
        putF32(b, m.porosity);
        putF32(b, m.hardness);
        putF32(b, m.light_emission);
        putU8 (b, m.palette_index);
    }

    // Run-length encode the index stream (x-fastest flat order).
    std::vector<std::pair<uint32_t, uint32_t>> runs;  // (length, palette_idx)
    for (size_t i = 0; i < count; ) {
        uint32_t idx = indices[i];
        size_t   j   = i + 1;
        while (j < count && indices[j] == idx) ++j;
        runs.emplace_back(static_cast<uint32_t>(j - i), idx);
        i = j;
    }
    putU32(b, static_cast<uint32_t>(runs.size()));
    for (const auto& r : runs) { putU32(b, r.first); putU32(b, r.second); }

    return b;
}

std::unique_ptr<Chunk> decodeChunkFile(const uint8_t* data, size_t size,
                                       const WorldIdentity& id) {
    Reader r{data, size};

    char magic[4];
    if (!r.take(magic, 4) || std::memcmp(magic, kMagic, 4) != 0) return nullptr;
    if (r.u32() != kVersion) return nullptr;

    const double voxelSize  = r.f64();
    const int    chunkSize  = static_cast<int>(r.u32());
    if (!r.ok) return nullptr;
    if (voxelSize != id.voxel_size_m || chunkSize != id.chunk_size_voxels) return nullptr;
    if (chunkSize <= 0 || chunkSize > static_cast<int>(kMaxDecodeChunkSizeVoxels)) return nullptr;

    ChunkCoord coord{r.i32(), r.i32(), r.i32()};
    if (!r.ok) return nullptr;

    const uint32_t paletteCount = r.u32();
    if (!r.ok || paletteCount == 0) return nullptr;
    // The declared count must fit in the bytes actually present, or the vector
    // allocation below becomes attacker-sized.
    if (paletteCount > r.remaining / kPaletteEntryBytes) return nullptr;
    std::vector<MaterialProperties> palette(paletteCount);
    for (uint32_t i = 0; i < paletteCount; ++i) {
        MaterialProperties& m = palette[i];
        m.density              = r.f32();
        m.structural_strength  = r.f32();
        m.thermal_conductivity = r.f32();
        m.porosity             = r.f32();
        m.hardness             = r.f32();
        m.light_emission       = r.f32();
        m.palette_index        = r.u8();
    }
    if (!r.ok) return nullptr;

    const size_t   expected = static_cast<size_t>(chunkSize) * chunkSize * chunkSize;
    const uint32_t runCount = r.u32();
    if (!r.ok) return nullptr;

    WorldCoord origin = chunkmath::chunkOrigin(coord, voxelSize, chunkSize);
    auto chunk = std::make_unique<Chunk>(coord, chunkSize, origin);
    Voxel* out = chunk->data();

    size_t filled = 0;
    for (uint32_t i = 0; i < runCount; ++i) {
        const uint32_t length = r.u32();
        const uint32_t idx    = r.u32();
        if (!r.ok || idx >= paletteCount || length == 0) return nullptr;
        if (filled + length > expected) return nullptr;  // overrun
        Voxel v;
        v.material = palette[idx];
        for (uint32_t k = 0; k < length; ++k) out[filled++] = v;
    }
    if (filled != expected) return nullptr;  // grid not fully covered

    return chunk;
}

// Decode without checking identity — used when receiving chunks over the network
// where the client may not yet know the exact WorldIdentity.
std::unique_ptr<Chunk> decodeChunkFilePermissive(const uint8_t* data, size_t size)
{
    Reader r{data, size};

    char magic[4];
    if (!r.take(magic, 4) || std::memcmp(magic, kMagic, 4) != 0) return nullptr;
    if (r.u32() != kVersion) return nullptr;

    const double voxelSize  = r.f64();
    const int    chunkSize  = static_cast<int>(r.u32());
    if (!r.ok || chunkSize <= 0 || chunkSize > static_cast<int>(kMaxDecodeChunkSizeVoxels))
        return nullptr;
    // No identity to compare against here, but the value still feeds chunkOrigin:
    // reject non-finite / non-positive sizes a hostile packet could carry.
    if (!std::isfinite(voxelSize) || voxelSize <= 0.0) return nullptr;

    ChunkCoord coord{r.i32(), r.i32(), r.i32()};
    if (!r.ok) return nullptr;

    const uint32_t paletteCount = r.u32();
    if (!r.ok || paletteCount == 0) return nullptr;
    if (paletteCount > r.remaining / kPaletteEntryBytes) return nullptr;
    std::vector<MaterialProperties> palette(paletteCount);
    for (uint32_t i = 0; i < paletteCount; ++i) {
        MaterialProperties& m = palette[i];
        m.density              = r.f32();
        m.structural_strength  = r.f32();
        m.thermal_conductivity = r.f32();
        m.porosity             = r.f32();
        m.hardness             = r.f32();
        m.light_emission       = r.f32();
        m.palette_index        = r.u8();
    }
    if (!r.ok) return nullptr;

    const size_t   expected = static_cast<size_t>(chunkSize) * chunkSize * chunkSize;
    const uint32_t runCount = r.u32();
    if (!r.ok) return nullptr;

    WorldCoord origin = chunkmath::chunkOrigin(coord, voxelSize, chunkSize);
    auto chunk = std::make_unique<Chunk>(coord, chunkSize, origin);
    Voxel* out = chunk->data();

    size_t filled = 0;
    for (uint32_t i = 0; i < runCount; ++i) {
        const uint32_t length = r.u32();
        const uint32_t idx    = r.u32();
        if (!r.ok || idx >= paletteCount || length == 0) return nullptr;
        if (filled + length > expected) return nullptr;
        Voxel v;
        v.material = palette[idx];
        for (uint32_t k = 0; k < length; ++k) out[filled++] = v;
    }
    if (filled != expected) return nullptr;

    return chunk;
}

// ── WorldSave ────────────────────────────────────────────────────────────────

WorldSave::WorldSave(std::string dir, WorldIdentity id)
    : dir_(std::move(dir)), id_(id) {
    std::error_code ec;
    std::filesystem::create_directories(dir_, ec);
    if (ec)
        std::cerr << "[WorldSave] could not create save dir '" << dir_
                  << "': " << ec.message() << "\n";
}

std::string WorldSave::filePath(ChunkCoord coord) const {
    return (std::filesystem::path(dir_) /
            ("c_" + std::to_string(coord.x) + "_" + std::to_string(coord.y) + "_" +
             std::to_string(coord.z) + ".vxc")).string();
}

bool WorldSave::hasChunk(ChunkCoord coord) const {
    std::error_code ec;
    return std::filesystem::exists(filePath(coord), ec);
}

bool WorldSave::saveChunk(const Chunk& chunk) const {
    const std::vector<uint8_t> bytes = encodeChunkFile(chunk, id_);
    markPending();  // a save has begun; cleared only by commitGeneration()
    // Write-to-temp-then-rename (see writeFileAtomic). The previous code opened
    // the live file with trunc, so a crash or full disk mid-write destroyed the
    // last good copy of the chunk.
    if (!writeFileAtomic(filePath(chunk.coord()), bytes.data(), bytes.size())) {
        std::cerr << "[WorldSave] atomic write failed: " << filePath(chunk.coord()) << "\n";
        return false;
    }
    return true;
}

int WorldSave::saveDirtyChunks(World& world) const {
    int saved = 0;
    for (const ChunkCoord c : world.dirtyChunkCoords()) {
        const Chunk* chunk = world.getChunk(c);
        if (chunk && saveChunk(*chunk)) {
            world.clearChunkDirty(c);
            ++saved;
        }
    }
    return saved;
}

std::unique_ptr<Chunk> WorldSave::tryLoadChunk(ChunkCoord coord) const {
    const std::string path = filePath(coord);
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return nullptr;
    const std::streamsize size = in.tellg();
    if (size <= 0) return nullptr;
    in.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) return nullptr;
    return decodeChunkFile(bytes.data(), bytes.size(), id_);
}

std::vector<uint8_t> WorldSave::loadRawChunkBytes(ChunkCoord coord) const {
    const std::string path = filePath(coord);
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return {};
    const std::streamsize size = in.tellg();
    if (size <= 0) return {};
    in.seekg(0);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!in.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
}

std::vector<ChunkCoord> WorldSave::listSavedChunks() const {
    std::vector<ChunkCoord> result;
    std::error_code ec;
    for (auto& entry : std::filesystem::directory_iterator(dir_, ec)) {
        if (ec) break;
        auto fn = entry.path().filename().string();
        // format: c_<x>_<y>_<z>.vxc
        if (fn.size() < 6 || fn.substr(0, 2) != "c_" || fn.substr(fn.size() - 4) != ".vxc")
            continue;
        auto stem = fn.substr(2, fn.size() - 6); // strip "c_" and ".vxc"
        int x, y, z;
        if (sscanf(stem.c_str(), "%d_%d_%d", &x, &y, &z) == 3)
            result.push_back({x, y, z});
    }
    return result;
}

// ── Blob / manifest implementation ───────────────────────────────────────────

namespace {

// Bitwise CRC32 (IEEE, reflected, poly 0xEDB88320). Table-less on purpose: blobs
// are written once per save, so simplicity beats speed and there is no static
// table to initialise.
uint32_t crc32(const uint8_t* data, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) {
        c ^= data[i];
        for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

constexpr char kBlobMagic[4]     = {'V', 'X', 'B', '1'};
constexpr char kManifestMagic[4] = {'V', 'X', 'M', '1'};
constexpr const char* kPendingName  = "pending.vxp";
constexpr const char* kManifestName = "manifest.vxm";

// Little-endian append/read helpers so files are identical across hosts.
void put32(std::vector<uint8_t>& b, uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((v >> (8*i)) & 0xFF); }
void put64(std::vector<uint8_t>& b, uint64_t v) { for (int i = 0; i < 8; ++i) b.push_back((v >> (8*i)) & 0xFF); }
bool get32(const std::vector<uint8_t>& b, size_t& o, uint32_t& v) {
    if (o + 4 > b.size()) return false;
    v = 0; for (int i = 0; i < 4; ++i) v |= uint32_t(b[o + i]) << (8*i);
    o += 4; return true;
}
bool get64(const std::vector<uint8_t>& b, size_t& o, uint64_t& v) {
    if (o + 8 > b.size()) return false;
    v = 0; for (int i = 0; i < 8; ++i) v |= uint64_t(b[o + i]) << (8*i);
    o += 8; return true;
}

bool validBlobName(const std::string& n) {
    if (n.empty() || n.size() > 64) return false;
    return std::all_of(n.begin(), n.end(), [](unsigned char c) {
        return std::isalnum(c) || c == '_' || c == '-';
    });
}

std::vector<uint8_t> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return {};
    const std::streamsize size = in.tellg();
    if (size <= 0) return {};
    in.seekg(0);
    std::vector<uint8_t> b(static_cast<size_t>(size));
    if (!in.read(reinterpret_cast<char*>(b.data()), size)) return {};
    return b;
}

// Write `bytes` to `<path>.tmp`, then rename over `path`. rename() is atomic on
// POSIX (and replaces the target on Windows via std::filesystem), so a reader
// or a crash only ever sees the old complete file or the new complete file.
bool writeFileAtomic(const std::string& path, const uint8_t* data, size_t n) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
        out.flush();
        if (!out) { out.close(); std::error_code ec; std::filesystem::remove(tmp, ec); return false; }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) { std::filesystem::remove(tmp, ec); return false; }
    return true;
}

struct BlobHeader { uint32_t version = 0; uint64_t length = 0; uint32_t crc = 0; };

// Parse+verify a blob file. On success fills `hdr` and (if non-null) `payload`.
bool parseBlob(const std::vector<uint8_t>& f, BlobHeader& hdr, std::vector<uint8_t>* payload) {
    // magic(4) version(4) length(8) crc(4) payload
    constexpr size_t kHdr = 4 + 4 + 8 + 4;
    if (f.size() < kHdr || std::memcmp(f.data(), kBlobMagic, 4) != 0) return false;
    size_t o = 4;
    get32(f, o, hdr.version); get64(f, o, hdr.length); get32(f, o, hdr.crc);
    if (hdr.length != f.size() - kHdr) return false;                 // truncated/extended
    if (crc32(f.data() + kHdr, hdr.length) != hdr.crc) return false; // bit-rot / torn write
    if (payload) payload->assign(f.begin() + kHdr, f.end());
    return true;
}

}  // namespace

std::string WorldSave::blobPath(const std::string& name) const {
    return (std::filesystem::path(dir_) / ("blob_" + name + ".vxb")).string();
}

void WorldSave::markPending() const {
    const auto p = std::filesystem::path(dir_) / kPendingName;
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) { std::ofstream(p, std::ios::binary).put('P'); }
}

bool WorldSave::saveBlob(const std::string& name, const std::vector<uint8_t>& bytes,
                         uint32_t blobFormatVersion) const {
    if (!validBlobName(name)) {
        std::cerr << "[WorldSave] rejected blob name '" << name << "'\n";
        return false;
    }
    markPending();
    std::vector<uint8_t> f;
    f.insert(f.end(), kBlobMagic, kBlobMagic + 4);
    put32(f, blobFormatVersion);
    put64(f, bytes.size());
    put32(f, crc32(bytes.data(), bytes.size()));
    f.insert(f.end(), bytes.begin(), bytes.end());
    return writeFileAtomic(blobPath(name), f.data(), f.size());
}

std::optional<std::vector<uint8_t>> WorldSave::loadBlob(const std::string& name) const {
    if (!validBlobName(name)) return std::nullopt;
    BlobHeader h; std::vector<uint8_t> payload;
    if (!parseBlob(readFile(blobPath(name)), h, &payload)) return std::nullopt;
    return payload;
}

uint32_t WorldSave::blobFormatVersion(const std::string& name) const {
    if (!validBlobName(name)) return 0;
    BlobHeader h;
    return parseBlob(readFile(blobPath(name)), h, nullptr) ? h.version : 0;
}

namespace {
struct ManifestEntry { uint32_t version; uint64_t length; uint32_t crc; };
struct Manifest { uint64_t generation = 0; std::map<std::string, ManifestEntry> blobs; };

bool readManifest(const std::string& path, Manifest& m) {
    const auto f = readFile(path);
    if (f.size() < 4 + 8 + 4 + 4 || std::memcmp(f.data(), kManifestMagic, 4) != 0) return false;
    // Trailing CRC32 over everything before it guards against a damaged manifest.
    uint32_t stored = 0; size_t co = f.size() - 4; get32(f, co, stored);
    if (crc32(f.data(), f.size() - 4) != stored) return false;
    size_t o = 4; uint32_t count = 0;
    if (!get64(f, o, m.generation) || !get32(f, o, count)) return false;
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t nlen = 0, ver = 0, crc = 0; uint64_t len = 0;
        if (!get32(f, o, nlen) || o + nlen > f.size() - 4) return false;
        std::string name(f.begin() + o, f.begin() + o + nlen); o += nlen;
        if (!get32(f, o, ver) || !get64(f, o, len) || !get32(f, o, crc)) return false;
        m.blobs[name] = {ver, len, crc};
    }
    return true;
}
}  // namespace

uint64_t WorldSave::committedGeneration() const {
    Manifest m;
    return readManifest((std::filesystem::path(dir_) / kManifestName).string(), m) ? m.generation : 0;
}

bool WorldSave::commitGeneration() const {
    Manifest m;
    const std::string mpath = (std::filesystem::path(dir_) / kManifestName).string();
    const uint64_t next = (readManifest(mpath, m) ? m.generation : 0) + 1;

    // Snapshot every valid blob on disk. Scanning (rather than tracking in
    // memory) means a freshly constructed WorldSave commits correctly too.
    Manifest out; out.generation = next;
    std::error_code ec;
    for (auto& e : std::filesystem::directory_iterator(dir_, ec)) {
        const std::string fn = e.path().filename().string();
        if (fn.rfind("blob_", 0) != 0 || e.path().extension() != ".vxb") continue;
        BlobHeader h;
        if (!parseBlob(readFile(e.path().string()), h, nullptr)) continue;  // skip damaged
        out.blobs[fn.substr(5, fn.size() - 5 - 4)] = {h.version, h.length, h.crc};
    }

    std::vector<uint8_t> b;
    b.insert(b.end(), kManifestMagic, kManifestMagic + 4);
    put64(b, out.generation);
    put32(b, static_cast<uint32_t>(out.blobs.size()));
    for (auto& [name, en] : out.blobs) {
        put32(b, static_cast<uint32_t>(name.size()));
        b.insert(b.end(), name.begin(), name.end());
        put32(b, en.version); put64(b, en.length); put32(b, en.crc);
    }
    put32(b, crc32(b.data(), b.size()));
    if (!writeFileAtomic(mpath, b.data(), b.size())) return false;

    // Only now is the save complete: drop the pending marker.
    std::filesystem::remove(std::filesystem::path(dir_) / kPendingName, ec);
    return !ec;
}

bool WorldSave::isConsistent() const {
    std::error_code ec;
    if (std::filesystem::exists(std::filesystem::path(dir_) / kPendingName, ec)) return false;
    Manifest m;
    const std::string mpath = (std::filesystem::path(dir_) / kManifestName).string();
    if (!std::filesystem::exists(mpath, ec)) return true;   // never committed, nothing pending
    if (!readManifest(mpath, m)) return false;               // manifest damaged
    for (auto& [name, en] : m.blobs) {
        BlobHeader h;
        if (!parseBlob(readFile(blobPath(name)), h, nullptr)) return false;
        if (h.length != en.length || h.crc != en.crc || h.version != en.version) return false;
    }
    return true;
}

}  // namespace persistence
