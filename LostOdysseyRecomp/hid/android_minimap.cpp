#include <stdafx.h>
#if LO_PLATFORM_ANDROID
#include "android_minimap.h"
#include "android_companion.h"
#include <kernel/memory.h>
#include <gpu/bc_decode.h>
#include <gpu/texture_layout.h>
#include <gpu/video.h>
#include <os/logger.h>
#include <jni.h>
#include <cmath>
#include <mutex>
#include <chrono>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
constexpr size_t kRecord = 29; // clip[4], texture ID, three (x,y,r,g,b,a,u,v) vertices
constexpr size_t kMaxTriangles = 8192;
struct Frame {
    uint64_t session{};
    Clock::time_point time{};
    std::vector<float> data;
};
std::mutex frameMutex;
Frame published;
thread_local Frame building;
thread_local uint32_t canvasAddress{};
thread_local unsigned depth{};
thread_local bool collecting{};
thread_local Clock::time_point lastBegin;

bool Range(uint32_t address, uint64_t size) {
    return address >= 0x10000 && uint64_t(address) + size <= 0x7BFF0000ull;
}
uint32_t Word(uint32_t address) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(g_memory.base + address)); }
float Float(uint32_t address) { return std::bit_cast<float>(Word(address)); }

struct Texture {
    std::array<uint32_t, 6> descriptor;
    uint32_t width{}, height{};
    std::vector<uint32_t> argb;
};
std::mutex textureMutex;
std::vector<Texture> textures;
size_t textureBytes{};
bool ObjectRange(uint32_t p, uint64_t size) {
    return Range(p, size) || (p >= 0xA0000000u && uint64_t(p) + size <= 0xC0000000ull);
}

int TextureId(uint32_t resource) {
    if (!resource || resource == Word(0x8336B164)) return 0;
    if (!ObjectRange(resource, 28)) return -1;
    const auto rhi = Word(resource + 24);
    if (!ObjectRange(rhi, 12)) return -1;
    const auto d3d = Word(rhi + 8);
    if (!ObjectRange(d3d, 52)) return -1;
    // Same D3D texture-header -> Xenos fetch conversion as retail 823BA578.
    std::array<uint32_t, 6> fetch;
    for (unsigned i = 0; i < 6; ++i) fetch[i] = Word(d3d + 28 + i * 4);
    fetch[1] = (((fetch[1] >> 20) + 512) & 0x1000) + (fetch[1] & 0x1FFFFFFF);
    fetch[5] = (((fetch[5] >> 20) + 512) & 0x1000) + (fetch[5] & 0x1FFFFE00);
    {
        std::lock_guard lock(textureMutex);
        for (size_t i = 0; i < textures.size(); ++i) if (textures[i].descriptor == fetch) return int(i + 1);
        if (textures.size() >= 32 || textureBytes >= 64 * 1024 * 1024) return -1;
    }
    const uint32_t format = fetch[1] & 63, endian = (fetch[1] >> 6) & 3;
    const uint32_t width = (fetch[2] & 8191) + 1, height = ((fetch[2] >> 13) & 8191) + 1;
    const uint32_t address = fetch[1] & 0xFFFFF000;
    const bool bc = gpu::bc_decode::IsBcFormat(format), tiled = (fetch[0] >> 31) != 0;
    if ((!bc && format != 2 && format != 6) || !address || width > 2048 || height > 2048) {
        static unsigned warnings = 0;
        if (warnings++ < 8) LOG_WARNING("native minimap texture unsupported: fmt={} {}x{} address={:#x}", format, width, height, address);
        return -1;
    }
    const uint32_t unit = bc ? 4 : 1, bytes = bc ? gpu::bc_decode::BytesPerBlock(format) : format == 2 ? 1 : 4;
    const uint32_t bx = (width + unit - 1) / unit, by = (height + unit - 1) / unit;
    const auto origin = (fetch[5] & (1u << 11)) ? gpu::PackedMipOffset2D(width, height, 0, unit, unit) : gpu::TextureBlockOffset{};
    const uint32_t pitch = (std::max(((fetch[0] >> 22) & 511) * 32 / unit, origin.x + bx) + 31) & ~31u;
    const uint64_t storage = uint64_t(pitch) * ((origin.y + by + 31) & ~31u) * bytes;
    if (uint64_t(address) + storage > 0x20000000ull) return -1;
    std::vector<uint8_t> linear(size_t(bx) * by * bytes);
    const auto* source = g_memory.base + 0xA0000000ull + address;
    for (uint32_t y = 0; y < by; ++y) for (uint32_t x = 0; x < bx; ++x) {
        const auto offset = tiled ? gpu::video::TiledOffset2D(x + origin.x, y + origin.y, pitch, std::countr_zero(bytes))
            : ((y + origin.y) * pitch + x + origin.x) * bytes;
        if (uint64_t(offset) + bytes > storage) return -1;
        auto* block = linear.data() + (size_t(y) * bx + x) * bytes;
        std::memcpy(block, source + offset, bytes);
        if (endian == 1 || (endian == 2 && bytes == 2))
            for (uint32_t i = 0; i + 1 < bytes; i += 2) std::swap(block[i], block[i + 1]);
        else if (endian == 2)
            for (uint32_t i = 0; i + 3 < bytes; i += 4) { std::swap(block[i], block[i + 3]); std::swap(block[i + 1], block[i + 2]); }
        else if (endian == 3)
            for (uint32_t i = 0; i + 3 < bytes; i += 4) { std::swap(block[i], block[i + 2]); std::swap(block[i + 1], block[i + 3]); }
    }
    const uint32_t decodedWidth = bx * unit;
    std::vector<uint8_t> rgba(size_t(decodedWidth) * by * unit * 4);
    if (bc) gpu::bc_decode::DecodeImage(format, linear.data(), size_t(bx) * bytes, bx, by, rgba.data(), size_t(decodedWidth) * 4);
    else for (size_t i = 0; i < size_t(bx) * by; ++i) {
        rgba[i*4] = linear[i*bytes]; rgba[i*4+1] = bytes == 4 ? linear[i*4+1] : 0;
        rgba[i*4+2] = bytes == 4 ? linear[i*4+2] : 0; rgba[i*4+3] = bytes == 4 ? linear[i*4+3] : 255;
    }
    Texture result{fetch, width, height, std::vector<uint32_t>(size_t(width) * height)};
    for (uint32_t y = 0; y < height; ++y) for (uint32_t x = 0; x < width; ++x) {
        const auto* p = rgba.data() + (size_t(y) * decodedWidth + x) * 4;
        const uint32_t channels[] = {p[0],p[1],p[2],p[3],0,255,0,255};
        uint32_t color[4];
        for (unsigned c = 0; c < 4; ++c) color[c] = channels[(fetch[3] >> (1 + 3*c)) & 7];
        result.argb[size_t(y)*width+x] = color[3]<<24 | color[0]<<16 | color[1]<<8 | color[2];
    }
    std::lock_guard lock(textureMutex);
    textureBytes += result.argb.size() * 4;
    textures.push_back(std::move(result));
    LOG_INFO("native minimap texture {}: fmt={} {}x{} (owned decoded resource)", textures.size(), format, width, height);
    return int(textures.size());
}
}

android_minimap::Scope::Scope(uint32_t manager, uint32_t canvas) {
    if (depth++) return;
    collecting = false;
    const uint64_t active = android_companion::Session();
    const auto now = Clock::now();
    if (!(active & 1) || now - lastBegin < std::chrono::milliseconds(250) ||
        !Range(manager, 324) || !Range(canvas, 60)) return;
    lastBegin = now;
    // Exact retail visibility gates, not teleport/debug-menu eligibility.
    const auto* bytes = g_memory.base + manager;
    if (!bytes[44] || !Word(manager + 32) || !bytes[45] || !bytes[46] || !bytes[48]) return;
    const float alpha = Float(manager + 288);
    const float x = Float(manager + 308), y = Float(manager + 312);
    const float width = Float(manager + 316), height = Float(manager + 320);
    if (!std::isfinite(alpha) || alpha <= 0 || !std::isfinite(x) || !std::isfinite(y) ||
        !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0 ||
        width > 4096 || height > 4096) return;
    building = {active, now, {x, y, width, height}};
    canvasAddress = canvas;
    collecting = true;
}

android_minimap::Scope::~Scope() {
    if (--depth || !collecting) return;
    collecting = false;
    if (building.session != android_companion::Session()) return;
    static bool reported = false;
    if (!reported && building.data.size() > 4) {
        size_t textured = 0;
        for (size_t i = 4; i + kRecord <= building.data.size(); i += kRecord)
            textured += building.data[i + 4] != 0;
        LOG_INFO("native minimap: {} triangles ({} textured), bounds {},{} {}x{}",
            (building.data.size() - 4) / kRecord, textured,
            building.data[0], building.data[1], building.data[2], building.data[3]);
        reported = true;
    }
    std::lock_guard lock(frameMutex);
    published = std::move(building);
}

void android_minimap::Triangle(uint32_t batch, uint32_t a, uint32_t b, uint32_t c, uint32_t texture) {
    if (!collecting || building.data.size() >= 4 + kMaxTriangles * kRecord || !Range(batch, 72)) return;
    const uint32_t vertices = Word(batch + 60), count = Word(batch + 64);
    if (count > 262144 || a >= count || b >= count || c >= count || !Range(vertices, uint64_t(count) * 48)) return;
    const uint32_t stack = Word(canvasAddress + 12), matrices = Word(canvasAddress + 16);
    if (!matrices || matrices > 64 || !Range(stack, uint64_t(matrices) * 64)) return;
    const uint32_t matrix = stack + (matrices - 1) * 64;
    float m[16];
    for (unsigned i = 0; i < 16; ++i) { m[i] = Float(matrix + i * 4); if (!std::isfinite(m[i])) return; }
    float record[kRecord]{};
    for (unsigned i = 0; i < 4; ++i) record[i] = float(Word(canvasAddress + 44 + i * 4));
    record[4] = float(TextureId(texture));
    const uint32_t indices[] = {a, b, c};
    for (unsigned i = 0; i < 3; ++i) {
        const uint32_t v = vertices + indices[i] * 48;
        float p[4];
        for (unsigned j = 0; j < 4; ++j) { p[j] = Float(v + j * 4); if (!std::isfinite(p[j])) return; }
        const float w = p[0]*m[3] + p[1]*m[7] + p[2]*m[11] + p[3]*m[15];
        if (!std::isfinite(w) || std::abs(w) < 1e-6f) return;
        const float x = ((p[0]*m[0] + p[1]*m[4] + p[2]*m[8] + p[3]*m[12]) / w + 1) * 640;
        const float y = (1 - (p[0]*m[1] + p[1]*m[5] + p[2]*m[9] + p[3]*m[13]) / w) * 360;
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x) > 100000 || std::abs(y) > 100000) return;
        record[5 + i*8] = x; record[6 + i*8] = y;
        for (unsigned j = 0; j < 4; ++j) {
            const float color = Float(v + 24 + j * 4);
            if (!std::isfinite(color)) return;
            record[7 + i*8 + j] = std::clamp(color, 0.0f, 1.0f);
        }
        record[11 + i*8] = Float(v + 16); record[12 + i*8] = Float(v + 20);
        if (!std::isfinite(record[11+i*8]) || !std::isfinite(record[12+i*8])) return;
    }
    building.data.insert(building.data.end(), std::begin(record), std::end(record));
}

extern "C" JNIEXPORT jintArray JNICALL
Java_io_github_freefrank_lostodyssey_CompanionSnapshot_nativeMinimapTexture(JNIEnv* env, jclass, jint id) {
    std::lock_guard lock(textureMutex);
    if (id <= 0 || size_t(id) > textures.size()) return nullptr;
    const auto& texture = textures[size_t(id)-1];
    auto result = env->NewIntArray(jsize(texture.argb.size()+2));
    if (!result) return nullptr;
    const jint size[] = {jint(texture.width), jint(texture.height)};
    env->SetIntArrayRegion(result, 0, 2, size);
    env->SetIntArrayRegion(result, 2, jsize(texture.argb.size()), reinterpret_cast<const jint*>(texture.argb.data()));
    return result;
}

extern "C" JNIEXPORT jfloatArray JNICALL
Java_io_github_freefrank_lostodyssey_CompanionSnapshot_nativeMinimap(JNIEnv* env, jclass) {
    std::vector<float> data;
    {
        std::lock_guard lock(frameMutex);
        const auto active = android_companion::Session();
        if ((active & 1) && published.session == active && Clock::now() - published.time < std::chrono::milliseconds(1500))
            data = published.data;
    }
    auto result = env->NewFloatArray(jsize(data.size()));
    if (result && !data.empty()) env->SetFloatArrayRegion(result, 0, jsize(data.size()), data.data());
    return result;
}

extern "C" PPC_FUNC(__imp__sub_82309B20);
PPC_FUNC(sub_82309B20) {
    android_minimap::Triangle(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32, ctx.r7.u32);
    __imp__sub_82309B20(ctx, base);
}
#endif
