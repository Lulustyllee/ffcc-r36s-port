// The game's hottest functions, in native code. GCCE01.cfg wraps each one: the wrapper gets the translated original,
// which still runs whatever a fast path does not cover. Layouts and names: FFCC-Decomp.
//
// FFCC_CHECK_NATIVES=1 (ffcc_test) also runs the original and counts results that differ.
#ifdef FFCC_TEST_HOOKS
#include "test_party.hpp"
#endif
#include "gcrt/io.hpp"
#include "gcrt/recomp.h"
#include "gcrt/runtime.hpp"
#include "starlet/gx/direct.hpp"
#include "starlet/gx/fast_shader.hpp"

#include <array>
#include <arm_neon.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// The guest's separate multiplies and adds must not be fused.
#pragma clang fp contract(off)

using gcrt::host;

namespace {

#define FFCC_NATIVE extern "C" __attribute__((used, visibility("default"))) void

std::uint32_t ldw(std::uint32_t ea) { return gc_ld32(gc_mem, ea); }
void stw(std::uint32_t ea, std::uint32_t v) { gc_st32(gc_mem, ea, v); }
std::uint16_t ldh(const std::uint8_t* p) {
    std::uint16_t v;
    std::memcpy(&v, p, 2);
    return __builtin_bswap16(v);
}
float ldf(std::uint32_t ea) { return gc_u2f(ldw(ea)); }
void stf(std::uint32_t ea, float v) { stw(ea, gc_f2u(v)); }
float32x4_t load4(const std::uint8_t* p) { return vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(p))); }

#ifdef FFCC_TEST_HOOKS
bool checking() {
    static const bool on = std::getenv("FFCC_CHECK_NATIVES") != nullptr;
    return on;
}
void checked(const char* what, bool same, unsigned (&count)[2]) {
    ++count[!same];
    if ((!same && count[1] <= 5) || (count[0] + count[1]) % 20000 == 0 || count[0] + count[1] == 500)
        gcrt::log("natives: %s: %u equal, %u different\n", what, count[0], count[1]);
}
#else
constexpr bool checking() { return false; }
void checked(const char*, bool, unsigned (&)[2]) {}
#endif

// ---- Map collision -------------------------------------------------------------------------------------------------
constexpr std::uint32_t kMapMng = 0x80244724, kHitCyl = 0x80244600, kHitMove = 0x80244680, kHitEdgeMin = 0x8032DC58,
                        kHitTMin = 0x8032DC60, kHitFlag = 0x8032DC68, kHitFace = 0x8032DC6C, kTreeCyl = 0x802446C8,
                        kTreeMove = 0x80244708, kTreeMask = 0x8032DC90;
constexpr std::uint32_t kMapObjNear = 0x800286E8, kOctTreeNear = 0x8002C4F8, kFaceCylinder = 0x80025BE8;

struct Box {
    float32x4_t low, high; // x, y, z and a lane that never rejects
};
Box load_box(std::uint32_t ea) {
    const std::uint8_t* p = host(ea);
    const float32x4_t low = load4(p), high = vextq_f32(load4(p + 8), load4(p + 8), 1);
    return {vsetq_lane_f32(0, low, 3), vsetq_lane_f32(0, high, 3)};
}
// CBound::CheckCross for boxes whose minima do not exceed their maxima; an empty box crosses nothing.
bool cross(const Box& a, const Box& b) {
    const uint32x4_t in = vandq_u32(vcleq_f32(a.low, b.high), vcleq_f32(b.low, a.high));
    return vminvq_u32(in) != 0;
}

struct ObjectInverse {
    std::uint8_t matrix[48]; // guest bytes it was made from
    bool usable;
    float32x4_t column[4];
};
ObjectInverse inverses[512];
const ObjectInverse& object_inverse(unsigned index, std::uint32_t matrix) {
    ObjectInverse& o = inverses[index];
    const std::uint8_t* at = host(matrix);
    if (o.usable && !std::memcmp(o.matrix, at, 48)) return o;
    std::memcpy(o.matrix, at, 48);
    float m[3][4];
    for (int r = 0; r < 3; ++r) vst1q_f32(m[r], load4(at + 16 * r));
    const float c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1], c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2],
                c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0], det = m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02;
    o.usable = det != 0 && std::isfinite(det);
    if (!o.usable) return o;
    const float d = 1 / det;
    const float i[3][3] = {
        {c00 * d, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * d, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * d},
        {c01 * d, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * d, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * d},
        {c02 * d, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * d, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * d}};
    float t[3];
    for (int r = 0; r < 3; ++r) t[r] = -(i[r][0] * m[0][3] + i[r][1] * m[1][3] + i[r][2] * m[2][3]);
    for (int k = 0; k < 3; ++k) o.column[k] = float32x4_t{i[0][k], i[1][k], i[2][k], 0};
    o.column[3] = float32x4_t{t[0], t[1], t[2], 0};
    return o;
}
float32x4_t transform(const ObjectInverse& o, float32x4_t v) {
    float32x4_t r = vfmaq_laneq_f32(o.column[3], o.column[0], v, 0);
    r = vfmaq_laneq_f32(r, o.column[1], v, 1);
    return vfmaq_laneq_f32(r, o.column[2], v, 2);
}

// CMapHit's loop over faces. CheckHitFaceCylinder rejects most faces by group, bounds or side; those that might pass
// still go to it, so a hit is always the game's own.
void near_faces(gc_ctx* c, std::uint32_t hit, std::uint32_t cylinder, std::uint32_t move, unsigned first,
                unsigned count, std::uint32_t mask) {
    std::memmove(host(kHitCyl), host(cylinder), 0x40);
    std::memmove(host(kHitMove), host(move), 12);
    if (!count) return;
    const std::uint32_t faces = ldw(hit + 0x20);
    const Box box = load_box(kHitCyl + 0x28);
    const float ax = ldf(kHitCyl + 0x18), ay = ldf(kHitCyl + 0x1C), az = ldf(kHitCyl + 0x20);
    const float slack = 1e-4f * (std::fabs(ax) + std::fabs(ay) + std::fabs(az));
    std::uint32_t face = faces + first * 0x50;
    for (unsigned k = 0; k < count; ++k, face += 0x50) {
        const std::uint8_t* f = host(face);
        __builtin_prefetch(f + 0x50 * 3);
        if (!cross(load_box(face + 0x10), box)) continue;
        const float32x4_t normal = load4(f);
        const float side = ax * normal[0] + ay * normal[1] + az * normal[2];
        if (side > slack) continue;
        if (!(ldw(kMapMng + 0x214E8 + f[0x47] * 0x14u) & mask)) continue;
        stw(kHitFace, face);
        c->r[3] = hit;
        c->r[4] = mask;
        gc_call(c, kFaceCylinder);
    }
    stw(kHitFace, face - 0x50);
}

void near_tree(gc_ctx* c, std::uint32_t tree, std::uint32_t node, const Box& box) {
    if (!cross(load_box(node), box)) return;
    if (const unsigned count = ldh(host(node + 0x3C)))
        near_faces(c, ldw(ldw(tree + 8) + 0xC), kTreeCyl, kTreeMove, ldh(host(node + 0x3E)), count, ldw(kTreeMask));
    for (unsigned k = 0; k < 8; ++k) {
        const std::uint32_t child = ldw(node + 0x1C + 4 * k);
        if (!child) return;
        near_tree(c, tree, child, box);
    }
}

// The map's solid objects by the box each fills in the world, four at a time: a search passes nearly all of them by.
// Made again when a frame ends or a matrix changes, so an object whose collision a script switches counts from the next
// frame on.
unsigned object_epoch = 1;
struct {
    unsigned epoch = 0, count = 0;
    std::uint32_t map = 0;
    int objects = 0;
    std::array<float, 512> center[3], extent[3], grown[3]; // GROWN: the part of the box's size that goes with the margin
    std::array<std::uint16_t, 512> index;
} solid;
void find_solid(std::uint32_t map, int objects) {
    solid.epoch = object_epoch, solid.map = map, solid.objects = objects, solid.count = 0;
    for (int k = 0; k < std::min(objects, 512); ++k) {
        const std::uint32_t object = map + 0x954 + k * 0xF0;
        const std::uint8_t* const o = host(object);
        __builtin_prefetch(o + 2 * 0xF0);
        const std::uint32_t data = ldw(object + 0xC);
        if (o[0x1D] != 2 || o[0x1F] != 0xFF || !data) continue;
        const bool usable = object_inverse(k, object + 0xB8).usable;
        float center[3], extent[3];
        for (int i = 0; i < 3; ++i) {
            const float low = ldf(data + 4 + i * 4), high = ldf(data + 0x10 + i * 4);
            center[i] = (low + high) * 0.5f, extent[i] = std::fabs(high - low) * 0.5f;
        }
        const unsigned n = solid.count++;
        solid.index[n] = std::uint16_t(k);
        for (int r = 0; r < 3; ++r) {
            float m[4], at, half = 0, grown = 0, size = 0;
            vst1q_f32(m, load4(host(object + 0xB8 + r * 16)));
            at = m[3];
            for (int i = 0; i < 3; ++i) {
                at += m[i] * center[i], half += std::fabs(m[i]) * extent[i], grown += std::fabs(m[i]);
                size += std::fabs(m[i] * center[i]);
            }
            solid.center[r][n] = at;
            solid.extent[r][n] = usable ? half + (size + half + std::fabs(m[3])) * 1e-3f : INFINITY;
            solid.grown[r][n] = grown;
        }
    }
    for (unsigned n = solid.count; n < std::min(512u, solid.count + 3); ++n)
        for (int r = 0; r < 3; ++r) solid.center[r][n] = solid.extent[r][n] = solid.grown[r][n] = 0;
}

bool near_map(gc_ctx* c, std::uint32_t map, std::uint32_t cylinder, std::uint32_t move, std::uint32_t mask) {
    const float mx = ldf(move), my = ldf(move + 4), mz = ldf(move + 8);
    if (mx == 0 && my == 0 && mz == 0) return false;
    stf(kHitTMin, 10);
    stw(kHitEdgeMin, std::uint32_t(-2));
    const float bottom[3] = {ldf(cylinder), ldf(cylinder + 4), ldf(cylinder + 8)};
    const float top[3] = {bottom[0] + mx, bottom[1] + my, bottom[2] + mz};
    for (int k = 0; k < 3; ++k) stf(cylinder + 12 + 4 * k, top[k]);
    const float32x4_t from = {bottom[0], bottom[1], bottom[2], 0}, to = {top[0], top[1], top[2], 0};
    const float margin = 1 + ldf(cylinder + 0x24);
    bool hit = false;
    const auto run = [&](std::uint32_t function, std::uint32_t self, std::uint32_t object) {
        gc_st8(gc_mem, kHitFlag, 0);
        c->r[3] = self, c->r[4] = cylinder, c->r[5] = move, c->r[6] = mask;
        gc_call(c, function);
        if (!gc_ld8(gc_mem, kHitFlag)) return;
        hit = true;
        stw(map + 0x22A78, object);
    };
    const int trees = std::int16_t(ldh(host(map + 8))), objects = std::int16_t(ldh(host(map + 0xC)));
    for (int k = 0; k < trees; ++k) {
        const std::uint32_t tree = map + 0x14 + k * 0x4C;
        run(kOctTreeNear, tree, ldw(tree + 8));
    }
    const auto test = [&](int k) {
        const std::uint32_t object = map + 0x954 + k * 0xF0;
        const std::uint8_t* o = host(object);
        if (o[0x1D] != 2 || o[0x1F] != 0xFF) return;
        const std::uint32_t data = ldw(object + 0xC);
        if (!data) return;
        if (k < 512) {
            if (const ObjectInverse& inverse = object_inverse(k, object + 0xB8); inverse.usable) {
                const float32x4_t a = transform(inverse, from), b = transform(inverse, to);
                // Wider than the game's box by more than the rounding of either, so only clear misses end here.
                const float32x4_t size = vmaxq_f32(vabsq_f32(a), vabsq_f32(b));
                const float32x4_t wide = vfmaq_n_f32(vdupq_n_f32(margin + 0.01f), size, 1e-4f);
                const Box box = {vsubq_f32(vminq_f32(a, b), wide), vaddq_f32(vmaxq_f32(a, b), wide)};
                if (!cross(load_box(data + 4), box)) return;
            }
        }
        run(kMapObjNear, object, object);
    };
    if (solid.epoch != object_epoch || solid.map != map || solid.objects != objects) find_solid(map, objects);
    float at[3], half[3];
    for (int i = 0; i < 3; ++i) {
        at[i] = (bottom[i] + top[i]) * 0.5f;
        half[i] = std::fabs(top[i] - bottom[i]) * 0.5f + std::fabs(at[i]) * 1e-3f + 0.05f;
    }
    for (unsigned n = 0; n < solid.count; n += 4) {
        uint32x4_t out = vdupq_n_u32(0);
        for (int i = 0; i < 3; ++i) {
            const float32x4_t apart = vabdq_f32(vld1q_f32(&solid.center[i][n]), vdupq_n_f32(at[i]));
            const float32x4_t reach = vfmaq_n_f32(vaddq_f32(vld1q_f32(&solid.extent[i][n]), vdupq_n_f32(half[i])),
                                                  vld1q_f32(&solid.grown[i][n]), margin + 0.05f);
            out = vorrq_u32(out, vcgtq_f32(apart, reach));
        }
        if (vminvq_u32(out)) continue;
        std::uint32_t miss[4];
        vst1q_u32(miss, out);
        for (unsigned i = 0; i < 4 && n + i < solid.count; ++i)
            if (!miss[i]) test(solid.index[n + i]);
    }
    for (int k = 512; k < objects; ++k) test(k);
    return hit;
}

// ---- Skinning ------------------------------------------------------------------------------------------------------
struct SkinMatrix {
    float32x4_t column[4];
};
struct Skinner {
    std::uint32_t skins;
    float load, store;
    SkinMatrix cache[256];
    std::uint8_t ready[256];

    const SkinMatrix& matrix(unsigned index) {
        SkinMatrix& m = cache[index];
        if (ready[index]) return m;
        ready[index] = 1;
        const std::uint8_t* p = host(skins + index * 0x64);
        const float32x4_t r0 = load4(p), r1 = load4(p + 16), r2 = load4(p + 32), r3 = vdupq_n_f32(0);
        const float32x4_t a = vtrn1q_f32(r0, r1), b = vtrn2q_f32(r0, r1), d = vtrn1q_f32(r2, r3),
                          e = vtrn2q_f32(r2, r3);
        const auto low = [](float32x4_t x, float32x4_t y) {
            return vreinterpretq_f32_f64(vtrn1q_f64(vreinterpretq_f64_f32(x), vreinterpretq_f64_f32(y)));
        };
        const auto high = [](float32x4_t x, float32x4_t y) {
            return vreinterpretq_f32_f64(vtrn2q_f64(vreinterpretq_f64_f32(x), vreinterpretq_f64_f32(y)));
        };
        m.column[0] = low(a, d), m.column[1] = low(b, e), m.column[2] = high(a, d), m.column[3] = high(b, e);
        return m;
    }
};
float32x4_t load_vector(const std::uint8_t* p, float scale) {
    const uint32x2_t w = vld1_lane_u32(reinterpret_cast<const std::uint32_t*>(p), vdup_n_u32(0), 0);
    const uint16x4_t xy = vreinterpret_u16_u32(w);
    const uint16x4_t xyz = vld1_lane_u16(reinterpret_cast<const std::uint16_t*>(p + 4), xy, 2);
    const int16x4_t v = vreinterpret_s16_u8(vrev16_u8(vreinterpret_u8_u16(xyz)));
    return vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(v)), scale);
}
void store_vector(std::uint8_t* p, float32x4_t v, float scale) {
    const int16x4_t n = vqmovn_s32(vcvtq_s32_f32(vmulq_n_f32(v, scale)));
    const uint8x8_t b = vrev16_u8(vreinterpret_u8_s16(n));
    vst1_lane_u32(reinterpret_cast<std::uint32_t*>(p), vreinterpret_u32_u8(b), 0);
    vst1_lane_u16(reinterpret_cast<std::uint16_t*>(p + 4), vreinterpret_u16_u8(b), 2);
}
// The guest's order: (x + z) + (y + 1), and (x + y) + z.
float32x4_t position(const SkinMatrix& m, float32x4_t v) {
    const float32x4_t a = vfmaq_laneq_f32(vmulq_laneq_f32(m.column[0], v, 0), m.column[2], v, 2);
    return vaddq_f32(a, vaddq_f32(vmulq_laneq_f32(m.column[1], v, 1), m.column[3]));
}
float32x4_t normal(const SkinMatrix& m, float32x4_t v) {
    const float32x4_t a = vaddq_f32(vmulq_laneq_f32(m.column[0], v, 0), vmulq_laneq_f32(m.column[1], v, 1));
    return vfmaq_laneq_f32(a, m.column[2], v, 2);
}

struct SkinCall {
    std::uint32_t size[3], skins, stream[3], from, to, normals_from, normals_to;
};
// False when the call needs the original.
bool skin(const SkinCall& s, const std::uint32_t* gqr, std::uint8_t* to, std::uint8_t* normals_to) {
    if (!s.size[0]) return !s.size[1] && !s.size[2];
    const std::uint32_t p = gqr[5], n = gqr[6], w = gqr[7];
    if (gqr_load_type(p) != 7 || gqr_store_type(p) != 7 || gqr_load_type(n) != 7 || gqr_store_type(n) != 7 ||
        (gqr_load_type(w) != 7 && gqr_load_type(w) != 5))
        return false;
    const float pl = gqr_pow2_(-gqr_exponent_(p >> 24)), ps = gqr_scale_(p >> 8);
    const float nl = gqr_pow2_(-gqr_exponent_(n >> 24)), ns = gqr_scale_(n >> 8);
    static Skinner skinner; // guest thread only
    skinner.skins = s.skins;
    std::memset(skinner.ready, 0, sizeof skinner.ready);
    const std::uint8_t *from = host(s.from), *normals_from = host(s.normals_from);

    const std::uint8_t* at = host(s.stream[0]);
    for (const std::uint8_t* end = at + s.size[0]; at < end;) {
        const unsigned index = ldh(at), v = ldh(at + 2) * 6u, count = ldh(at + 4);
        if (index > 255) return false;
        const SkinMatrix& m = skinner.matrix(index);
        store_vector(to + v, position(m, load_vector(from + v, pl)), ps);
        at += 6;
        for (unsigned k = 0; k < count; ++k, at += 2) {
            const unsigned o = ldh(at) * 6u;
            store_vector(normals_to + o, normal(m, load_vector(normals_from + o, nl)), ns);
        }
    }
    at = host(s.stream[1]);
    for (const std::uint8_t* end = at + s.size[1]; at < end;) {
        const unsigned i0 = ldh(at), i1 = ldh(at + 2), v = ldh(at + 8) * 6u, count = ldh(at + 10);
        if (i0 > 255 || i1 > 255) return false;
        const float w0 = gqr_load(w, at + 4), w1 = gqr_load(w, at + 6);
        const SkinMatrix &a = skinner.matrix(i0), &b = skinner.matrix(i1);
        const float32x4_t x = load_vector(from + v, pl);
        store_vector(to + v, vfmaq_n_f32(vmulq_n_f32(position(a, x), w0), position(b, x), w1), ps);
        at += 12;
        for (unsigned k = 0; k < count; ++k, at += 2) {
            const unsigned o = ldh(at) * 6u;
            const float32x4_t y = load_vector(normals_from + o, nl);
            store_vector(normals_to + o, vfmaq_n_f32(vmulq_n_f32(normal(a, y), w0), normal(b, y), w1), ns);
        }
    }
    // Adds to what an earlier entry stored.
    at = host(s.stream[2]);
    for (const std::uint8_t* end = at + s.size[2]; at < end;) {
        const unsigned index = ldh(at), v = ldh(at + 4) * 6u, count = ldh(at + 6);
        if (index > 255) return false;
        const float w0 = gqr_load(w, at + 2);
        const SkinMatrix& m = skinner.matrix(index);
        store_vector(to + v, vfmaq_n_f32(load_vector(to + v, pl), position(m, load_vector(from + v, pl)), w0), ps);
        at += 8;
        for (unsigned k = 0; k < count; ++k, at += 2) {
            const unsigned o = ldh(at) * 6u;
            const float32x4_t y = normal(m, load_vector(normals_from + o, nl));
            store_vector(normals_to + o, vfmaq_n_f32(load_vector(normals_to + o, nl), y, w0), ns);
        }
    }
    return true;
}

// ---- Light maps ----------------------------------------------------------------------------------------------------
struct LightMap {
    unsigned age = 0;
    std::uint8_t inputs[0xB8 + 0x30];
};
LightMap light_maps[32];
unsigned frame = 0; // counted by Flip
struct {
    unsigned frame = ~0u;
    std::uint32_t texture = 0, in[4] = {}, out[4] = {};
} back_copy;
std::uint8_t shadow_matrices[0x60]; // CFullScreenShadow's m_depthMtx and m_depthScaleMtx
bool shadow_matrices_known = false, shadow_skipped = false;

} // namespace

// CMapObj::CalcMtx
FFCC_NATIVE wrap_FfObjectMatrix(gc_ctx* c, gc_func original) {
    ++object_epoch;
    original(c);
}
FFCC_NATIVE wrap_FfMapNear(gc_ctx* c, gc_func original) {
    const std::uint32_t map = c->r[3], cylinder = c->r[4], move = c->r[5], mask = c->r[6];
    if (!checking()) {
        c->r[3] = near_map(c, map, cylinder, move, mask);
        return;
    }
    static unsigned count[2];
    std::uint8_t before[0x124], after[0x124], flags[0x20], flags_after[0x20];
    std::memcpy(before, host(kHitCyl), sizeof before), std::memcpy(flags, host(kHitEdgeMin), sizeof flags);
    const bool hit = near_map(c, map, cylinder, move, mask);
    std::memcpy(after, host(kHitCyl), sizeof after), std::memcpy(flags_after, host(kHitEdgeMin), sizeof flags_after);
    const std::uint32_t object = ldw(map + 0x22A78);
    std::memcpy(host(kHitCyl), before, sizeof before), std::memcpy(host(kHitEdgeMin), flags, sizeof flags);
    c->r[3] = map, c->r[4] = cylinder, c->r[5] = move, c->r[6] = mask;
    original(c);
    // Of a miss the callers read only the return value. Of a hit: the *_min globals and the object.
    bool same = (c->r[3] != 0) == hit;
    if (hit) same = same && object == ldw(map + 0x22A78) && !std::memcmp(after + 0x40, host(0x80244640), 0x28) &&
                    !std::memcmp(flags_after, host(kHitEdgeMin), 4) && !std::memcmp(flags_after + 8, host(kHitTMin), 8);
    checked(hit ? "collision hit" : "collision", same, count);
}
FFCC_NATIVE wrap_FfHitNear(gc_ctx* c, gc_func) {
    near_faces(c, c->r[3], c->r[4], c->r[5], 0, ldh(host(c->r[3] + 2)), c->r[6]);
}
FFCC_NATIVE wrap_FfHitNearRange(gc_ctx* c, gc_func) {
    near_faces(c, c->r[3], c->r[4], c->r[5], c->r[6] & 0xFFFF, c->r[7] & 0xFFFF, c->r[8]);
}
FFCC_NATIVE wrap_FfTreeNear(gc_ctx* c, gc_func) { near_tree(c, c->r[3], c->r[4], load_box(kTreeCyl + 0x28)); }

void finish_frame(gc_ctx* c);
FFCC_NATIVE wrap_FfSkin(gc_ctx* c, gc_func original) {
    finish_frame(c);
    const std::uint32_t sp = c->r[1];
    const SkinCall s = {{c->r[4], c->r[5], c->r[6]}, c->r[7], {c->r[8], c->r[9], c->r[10]}, ldw(sp + 8), ldw(sp + 12),
                        ldw(sp + 16), ldw(sp + 20)};
    if (!checking()) {
        if (!skin(s, c->gqr, host(s.to), host(s.normals_to))) original(c);
        return;
    }
    static unsigned count[2];
    static std::uint8_t mine[2][0x60000];
    std::memcpy(mine[0], host(s.to), sizeof mine[0] / 2), std::memcpy(mine[1], host(s.normals_to), sizeof mine[1] / 2);
    const bool done = skin(s, c->gqr, mine[0], mine[1]);
    original(c);
    bool same = done;
    // Of each stream, the vectors it names.
    static constexpr unsigned kHead[3] = {6, 12, 8}, kVertex[3] = {2, 8, 4}, kCount[3] = {4, 10, 6};
    int worst = 0;
    for (unsigned k = 0; k < 3 && done; ++k) {
        const std::uint8_t* at = host(s.stream[k]);
        for (const std::uint8_t* end = at + s.size[k]; at < end;) {
            const auto compare = [&](const std::uint8_t* a, const std::uint8_t* b) {
                for (int i = 0; i < 6; i += 2) worst = std::max(worst, std::abs(std::int16_t(ldh(a + i)) - std::int16_t(ldh(b + i))));
            };
            const unsigned v = ldh(at + kVertex[k]) * 6u, n = ldh(at + kCount[k]);
            compare(mine[0] + v, host(s.to) + v);
            at += kHead[k];
            for (unsigned i = 0; i < n; ++i, at += 2) compare(mine[1] + ldh(at) * 6u, host(s.normals_to) + ldh(at) * 6u);
        }
    }
    if (worst > 1) gcrt::log("natives: skin differs by %d\n", worst);
    checked("skin", same && worst == 0, count);
}

// The bump lights' specular maps, drawn and copied for each light in each frame. They change only with the light and,
// for those in view space, with the camera. An unchanged one stays; the moving ones are redrawn together, every fourth
// frame, and the frames between skip the whole step with its clearing copy.
unsigned light_map_interval() {
    static const unsigned every = std::getenv("FFCC_LIGHT_MAPS") ? std::atoi(std::getenv("FFCC_LIGHT_MAPS")) : 4;
    return every;
}
// CLightPcs::m_bumpLights, four targets of eight lights.
constexpr std::uint32_t kBumpLights = 0x80267F48 + 0x1C3C, kBumpLightSize = 0x138, kHasTexture = 0xB0;
struct LightMapState {
    std::uint8_t inputs[sizeof LightMap::inputs];
    bool moved, due;
};
LightMapState light_map_state(const LightMap& m, std::uint32_t light) {
    LightMapState s{};
    std::memcpy(s.inputs, host(light), 0xB8);
    if (s.inputs[0xB1] == 1) std::memcpy(s.inputs + 0xB8, host(0x80267768 + 0xD0), 0x30);
    s.moved = std::memcmp(s.inputs, m.inputs, sizeof s.inputs) != 0;
    // The textures may have moved to other memory, or a new stage loaded over them.
    const bool elsewhere = std::memcmp(s.inputs + 0xB0, m.inputs + 0xB0, 8) != 0;
    s.due = elsewhere || m.age + 1 >= (s.moved ? light_map_interval() : 32u);
    return s;
}

// CLightPcs::MakeLightMap
FFCC_NATIVE wrap_FfLightMaps(gc_ctx* c, gc_func original) {
    constexpr std::uint32_t kSetCullMode = 0x801A160C, kSetAlphaUpdate = 0x801A4C3C;
    bool due = light_map_interval() < 2;
    for (unsigned i = 0; i < 32 && !due; ++i) {
        const std::uint32_t light = kBumpLights + i * kBumpLightSize;
        due = *host(light + kHasTexture) && light_map_state(light_maps[i], light).due;
    }
    if (due) {
        back_copy.frame = ~0u;
        return original(c);
    }
    for (auto& m : light_maps) ++m.age;
    // What the step leaves set.
    c->r[3] = 1;
    gc_call(c, kSetCullMode);
    c->r[3] = 0;
    gc_call(c, kSetAlphaUpdate);
}
// CLightPcs::CBumpLight::MakeLightMap
FFCC_NATIVE wrap_FfLightMap(gc_ctx* c, gc_func original) {
    const std::uint32_t index = (c->r[3] - kBumpLights) / kBumpLightSize;
    if (index >= 32 || light_map_interval() < 2) return original(c);
    LightMap& m = light_maps[index];
    const LightMapState s = light_map_state(m, c->r[3]);
    if (!s.due && !s.moved) {
        ++m.age;
        return;
    }
    m.age = 0;
    std::memcpy(m.inputs, s.inputs, sizeof s.inputs);
    original(c);
}

// ---- Copies of the screen ------------------------------------------------------------------------------------------
// CGraphic::GetBackBufferRect: effects that refract the scene each copy the screen. Those of one frame share a copy.
FFCC_NATIVE wrap_FfBackRect(gc_ctx* c, gc_func original) {
    static const bool share = !std::getenv("FFCC_OWN_COPIES");
    const std::uint32_t clear = c->r[8], out[4] = {c->r[4], c->r[5], c->r[6], c->r[7]};
    std::uint32_t in[4];
    for (int i = 0; i < 4; ++i) in[i] = ldw(out[i]);
    if (share && !clear && back_copy.frame == frame && !std::memcmp(in, back_copy.in, sizeof in)) {
        for (int i = 0; i < 4; ++i) stw(out[i], back_copy.out[i]);
        c->r[3] = back_copy.texture;
        return;
    }
    original(c);
    back_copy.frame = clear ? ~0u : frame;
    back_copy.texture = c->r[3];
    std::memcpy(back_copy.in, in, sizeof in);
    for (int i = 0; i < 4; ++i) back_copy.out[i] = ldw(out[i]);
}
// The game's cached GX setters.
template <class... T> void guest(gc_ctx* c, std::uint32_t function, T... arguments) {
    unsigned r = 3;
    ((c->r[r++] = static_cast<std::uint32_t>(arguments)), ...);
    gc_call(c, function);
}
unsigned scaled(unsigned v, unsigned by) { return std::min(255u, (v * by + 127) / 255); }
constexpr std::uint32_t kInitTexObj = 0x801A2C80, kClearVtxDesc = 0x801A0014, kSetVtxDesc = 0x8019FB4C, kSetVtxAttrFmt = 0x801A004C,
                        kSetTexCoordGen = 0x801A0854, kSetNumTexGens = 0x801A0B24, kGxBegin = 0x801A13A8, kModelVertices = 0x2C; // CMapMesh, after its u16 vertex count.

// pppRenderMiasma, the haze outside the chalice's sphere, runs in every dungeon: it saves the screen, draws the sphere's
// mask over it, copies that, draws the screen back, and draws the haze and the sphere's rim through the mask. For want
// of memory it does so for the upper and the lower half in turn. Here one pass does both (GCCE01.cfg pokes the loop's
// count), with the copies in memory the console doesn't have. Every other frame draws only the haze and the rim, through
// the copies of the frame before.
//
// With one mask there are neither copies nor a mask. The sphere is exact enough to compute: one quad reads each pixel's
// depth from the tile buffer and draws the haze outside the radius and the rim on it (Starlet's effect 1). A tiled GPU
// then keeps the screen in its tiles instead of storing and reloading it, with its depth, for each copy.
struct {
    std::uint32_t object = 0, step = 0;
    unsigned frame = 0, copies = 0;
    bool running = false, full = false, reuse = false, computed = false;
    std::uint32_t model = 0, work = 0; // MiasmaFrameWork: the rim's color, times 128.
    float radius = 0; // The model's.
    std::uint8_t textures[3][32];
} miasma;
unsigned miasma_level() {
    static const unsigned level = std::getenv("FFCC_MIASMA") ? std::atoi(std::getenv("FFCC_MIASMA")) : 3;
    return level;
}

FFCC_NATIVE wrap_FfMiasma(gc_ctx* c, gc_func original) {
    constexpr std::uint32_t kHalfHeight = 0x803308D4; // pppMiasma.cpp's 224.0f
    if (ldf(kHalfHeight) == 224.0f) stf(kHalfHeight, 448.0f);
    const bool next = miasma.object == c->r[3] && miasma.frame + 1 == frame && miasma.full;
    // On the frames that draw the shadow map, if there is one.
    miasma.reuse = miasma_level() > 1 && next && !shadow_skipped;
    miasma.full = !miasma.reuse;
    miasma.object = c->r[3];
    miasma.step = c->r[4];
    miasma.frame = frame;
    miasma.copies = 0;
    miasma.running = true;
    // m_arg3: 0 draws the haze and the rim, 1 the haze alone, 2 the rim alone.
    miasma.computed = miasma_level() > 2 && !*host(miasma.step + 0x31) && *host(miasma.step + 0x10) != 2 &&
                      starlet::gx::depth_fetch_supported();
    if (miasma.computed) miasma.full = miasma.reuse = false;
    miasma.work = c->r[3] + 0x80 + ldw(ldw(c->r[5] + 0xC) + 8);
#ifdef FFCC_TEST_HOOKS
    static unsigned calls, reused, shadows;
    ++calls, reused += miasma.reuse, shadows += shadow_skipped;
    if (calls % 400 == 0) gcrt::log("natives: miasma: %u calls, %u reused, %u with an old shadow, frame %u, object %08x\n", calls, reused, shadows, frame, c->r[3]);
#endif
    original(c);
    miasma.running = false;
}
// CGraphic::GetBackBufferRect2, which most effects point at the same memory.
FFCC_NATIVE wrap_FfBackRect2(gc_ctx* c, gc_func original) {
    if (!miasma.running) {
        back_copy.frame = ~0u;
        return original(c);
    }
    if (miasma.computed) {
        // The game still loads its textures.
        static std::uint8_t unused[32];
        static bool made = false;
        const std::uint32_t object = c->r[5];
        if (made) {
            std::memcpy(host(object), unused, sizeof unused);
            return;
        }
        guest(c, kInitTexObj, object, 0x80000000u + gcrt::kRamSize, 8, 8, 1, 0, 0, 0);
        std::memcpy(unused, host(object), sizeof unused);
        made = true;
        return;
    }
    std::uint8_t* const kept = miasma.textures[std::min(miasma.copies++, 2u)];
    const std::uint32_t texture = c->r[5];
    if (miasma.reuse) {
        std::memcpy(host(texture), kept, sizeof miasma.textures[0]);
        return;
    }
    c->r[4] = 0x80000000u + gcrt::kRamSize;
    original(c);
    std::memcpy(kept, host(texture), sizeof miasma.textures[0]);
}
// RenderColorQuad, pppDrawMesh and RenderTextureQuad: what makes the mask and draws the screen back.
FFCC_NATIVE wrap_FfMiasmaMask(gc_ctx* c, gc_func original) {
    if (miasma.running && miasma.computed) {
        if (static_cast<std::uint32_t>(c->lr) == 0x8010963C) miasma.model = c->r[3]; // The mask's second pppDrawMesh.
        return;
    }
    if (!(miasma.running && miasma.reuse)) original(c);
}

constexpr unsigned kCPrev = 0, kCTexture = 8, kCKonst = 14, kCZero = 15, kAPrev = 0, kATexture = 4, kAKonst = 6, kAZero = 7;
void tev(gc_ctx* c, unsigned stage, unsigned coordinate, unsigned map, const unsigned (&color)[4],
         const unsigned (&alpha)[4], unsigned alpha_scale = 0) {
    guest(c, 0x801028D0, stage, color[0], color[1], color[2], color[3]);
    guest(c, 0x801027DC, stage, 0, 0, 0, 1, 0);
    guest(c, 0x80102860, stage, alpha[0], alpha[1], alpha[2], alpha[3]);
    guest(c, 0x80102758, stage, 0, 0, alpha_scale, 1, 0);
    guest(c, 0x8010266C, stage, coordinate, map, 4);
    guest(c, 0x801A43FC, stage, 0x0C); // K0
    guest(c, 0x801A4468, stage, 0x1C); // K0's alpha
}
struct Color {
    unsigned r, g, b, a;
};
Color color_at(std::uint32_t ea) {
    const std::uint32_t v = ldw(ea);
    return {v >> 24, v >> 16 & 255, v >> 8 & 255, v & 255};
}
// Draws the quad with K0 and two stages in place of the game's.
void miasma_quad(gc_ctx* c, gc_func original, Color k, unsigned stages) {
    const std::uint32_t at = c->r[6], color = ldw(at);
    std::uint32_t saved[9];
    std::memcpy(saved, &c->r[3], sizeof saved);
    stw(at, k.r << 24 | k.g << 16 | k.b << 8 | k.a);
    guest(c, 0x801A4388, 0, at);
    stw(at, color);
    guest(c, 0x801A4870, stages);
    std::memcpy(&c->r[3], saved, sizeof saved);
    original(c);
}
void put(float v) {
    std::uint8_t b[4];
    const std::uint32_t w = __builtin_bswap32(gc_f2u(v));
    std::memcpy(b, &w, sizeof b);
    gcrt::GatherPipe::write(b, sizeof b);
}
void set_effect(std::uint8_t effect) {
    const std::uint8_t b[5] = {0x61, starlet::gx::effect_register, 0, 0, effect};
    gcrt::GatherPipe::write(b, sizeof b);
}
// In place of CUtil::RenderQuadTex2 for the haze.
void miasma_draw(gc_ctx* c, Color haze, unsigned k) {
    const std::uint32_t matrix = miasma.object + 0x40, screen = 0x80267768 + 0x94, work = miasma.work;
    static std::uint32_t model = 0;
    if (model != miasma.model) {
        // pppModelSt: a sphere around the origin.
        model = miasma.model;
        miasma.radius = 0;
        const std::uint32_t vertices = ldw(model + kModelVertices);
        for (unsigned i = 0, n = ldw(model) >> 16; i < n; ++i) {
            const float x = ldf(vertices + 12 * i), y = ldf(vertices + 12 * i + 4), z = ldf(vertices + 12 * i + 8);
            miasma.radius = std::max(miasma.radius, std::sqrt(x * x + y * y + z * z));
        }
    }
    const float ax = ldf(matrix), ay = ldf(matrix + 16), az = ldf(matrix + 32);
    const float radius = miasma.radius * std::sqrt(ax * ax + ay * ay + az * az);
    const float x = ldf(matrix + 12), y = ldf(matrix + 28), z = ldf(matrix + 44);
    const float sx = ldf(screen), ox = ldf(screen + 8), sy = ldf(screen + 20), oy = ldf(screen + 24),
                p4 = ldf(screen + 40), p5 = ldf(screen + 44);
    // The game's rim has (1 - mask) * mask of the filtered mask, at most a quarter.
    const auto channel = [&](unsigned i) { return ldw(work + 2 * (i & 2)) >> (i & 1 ? 7 : 23) & 255; };
    const unsigned a = channel(3), scale = *host(miasma.step + 0x30), shift = scale == 1 || scale == 2 ? scale : 0;
    const Color rim{scaled(channel(0), a), scaled(channel(1), a), scaled(channel(2), a),
                    *host(miasma.step + 0x10) == 1 ? 0 : std::min(255u, (a << shift) / 4)};
    const std::uint32_t color = c->r[6], kept = ldw(color);
    const auto constant = [&](unsigned i, const Color& v) {
        stw(color, v.r << 24 | v.g << 16 | v.b << 8 | v.a);
        guest(c, 0x801A4388, i, color);
    };
    constant(0, {scaled(haze.r, k), scaled(haze.g, k), scaled(haze.b, k), scaled(haze.a, k)});
    constant(1, rim);
    stw(color, kept);
    tev(c, 0, 0xFF, 0xFF, {kCZero, kCZero, kCZero, kCKonst}, {kAZero, kAZero, kAZero, kAKonst});
    guest(c, 0x801A4870, 1);
    guest(c, kClearVtxDesc);
    guest(c, kSetVtxDesc, 9, 1);
    guest(c, kSetVtxAttrFmt, 7, 9, 1, 4, 0);
    for (unsigned i = 0; i < 5; ++i) {
        guest(c, kSetVtxDesc, 13 + i, 1);
        guest(c, kSetVtxAttrFmt, 7, 13 + i, 1, 4, 0);
        guest(c, kSetTexCoordGen, i, 1, 4 + i, 60, 0, 125);
    }
    guest(c, kSetNumTexGens, 5);
    set_effect(1);
    guest(c, kGxBegin, 0x80, 7, 4);
    for (const auto [px, py] : {std::pair{0, 0}, {1, 0}, {1, 1}, {0, 1}}) {
        for (const float v : {px * 640.0f, py * 448.0f, 0.0f, (2.0f * px - 1 + ox) / sx, (1 - 2.0f * py + oy) / sy, x, y,
                              z, radius, 1 - p4, p5, 2 / (640 * sx), 0.0f})
            put(v);
    }
    set_effect(0);
#ifdef FFCC_TEST_HOOKS
    static bool told = false;
    if (!told) gcrt::log("natives: miasma: center %.1f %.1f %.1f radius %.1f (model %.1f), haze %u,%u,%u,%u rim %u,%u,%u,%u, screen %f %f %f %f\n", x, y, z, radius, miasma.radius, scaled(haze.r, k), scaled(haze.g, k), scaled(haze.b, k), scaled(haze.a, k), rim.r, rim.g, rim.b, rim.a, sx, sy, p4, p5);
    told = true;
#endif
}
// The haze: stages 0-3 make min(1 - mask, K) times the raster color, and stage 4 scales its alpha by one channel of the
// screen. The mask is 0 or 1 but for its filtered edge, so K0 can hold the product.
FFCC_NATIVE wrap_FfMiasmaHaze(gc_ctx* c, gc_func original) {
    if (!miasma.running || !miasma_level()) return original(c);
    const Color ras = color_at(c->r[6]);
    const unsigned k = *host(miasma.step + 0x32);
    std::uint32_t saved[9];
    std::memcpy(saved, &c->r[3], sizeof saved);
    if (miasma.computed) return miasma_draw(c, ras, k);
    tev(c, 0, 0, 0, {kCZero, kCZero, kCZero, kCKonst}, {kAKonst, kAZero, kATexture, kAZero});
    tev(c, 1, 1, 1, {kCZero, kCZero, kCZero, kCPrev}, {kAZero, kATexture, kAPrev, kAZero});
    std::memcpy(&c->r[3], saved, sizeof saved);
    miasma_quad(c, original, {scaled(ras.r, k), scaled(ras.g, k), scaled(ras.b, k), scaled(ras.a, k)}, 2);
}
// The rim: between two masks, or where the filtered mask is neither 0 nor 1.
FFCC_NATIVE wrap_FfMiasmaRim(gc_ctx* c, gc_func original) {
    if (!miasma.running || !miasma_level()) return original(c);
    if (miasma.computed) return;
    const Color ras = color_at(c->r[6]);
    const std::uint8_t scale = *host(miasma.step + 0x30), two_masks = *host(miasma.step + 0x31);
    const unsigned shift = scale == 1 || scale == 2 ? scale : 0;
    std::uint32_t saved[9];
    std::memcpy(saved, &c->r[3], sizeof saved);
    Color k{scaled(ras.r, ras.a), scaled(ras.g, ras.a), scaled(ras.b, ras.a), ras.a};
    if (two_masks) {
        tev(c, 0, 0, 0, {kCZero, kCKonst, kCTexture, kCZero}, {kAZero, kAKonst, kATexture, kAZero});
        tev(c, 1, 0, 1, {kCPrev, kCZero, kCTexture, kCZero}, {kAPrev, kAZero, kATexture, kAZero});
        k.a = std::min(255u, scaled(std::min(255u, 4 * ras.a), ras.a) << shift);
    } else {
        tev(c, 0, 0, 0, {kCZero, kCZero, kCZero, kCKonst}, {kAKonst, kAZero, kATexture, kAZero});
        tev(c, 1, 0, 0, {kCZero, kCZero, kCZero, kCPrev}, {kAZero, kAPrev, kATexture, kAZero}, shift);
    }
#ifdef FFCC_TEST_HOOKS
    static bool told = false;
    if (!told) gcrt::log("natives: miasma: haze %u, two masks %u, scale %u, K %u, color %08x\n", *host(miasma.step + 0x10), two_masks, scale, *host(miasma.step + 0x32), ldw(saved[3]));
    told = true;
#endif
    std::memcpy(&c->r[3], saved, sizeof saved);
    miasma_quad(c, original, k, 2);
}

// ---- Shadow map ----------------------------------------------------------------------------------------------------
// The stage's shadow map is a second drawing of the scene. It lies in world space, so every other frame reuses it with
// the matrices it was drawn with.
constexpr std::uint32_t kShadowMatrices = 0x88, kShadowOfCamera = 0x31C, kShadowEnabled = 0x404;
FFCC_NATIVE wrap_FfShadowBegin(gc_ctx* c, gc_func original) {
    static const unsigned every = std::getenv("FFCC_SHADOWS") ? std::atoi(std::getenv("FFCC_SHADOWS")) : 2;
    static unsigned age = 0;
    static std::uint32_t stage = 0;
    shadow_skipped = false;
    if (every < 2 || !*host(c->r[3] + kShadowEnabled)) {
        age = 0;
        return original(c);
    }
    // The texture's address and the light's angle change with the stage.
    const std::uint32_t shadow = c->r[3] + kShadowOfCamera, now = ldw(shadow) ^ ldw(shadow + 0x48) ^ ldw(shadow + 0x4C);
    if (age && age < every && now == stage && shadow_matrices_known) {
        ++age;
        shadow_skipped = true;
        return;
    }
    stage = now;
    age = 1;
    original(c);
}
FFCC_NATIVE wrap_FfShadowDraw(gc_ctx* c, gc_func original) {
    if (!shadow_skipped) original(c);
}
FFCC_NATIVE wrap_FfShadowEnd(gc_ctx* c, gc_func original) {
    constexpr std::uint32_t kSetCullMode = 0x801A160C, kSetZMode = 0x801A4C68;
    const std::uint32_t matrices = c->r[3] + kShadowOfCamera + kShadowMatrices;
    if (!*host(c->r[3] + kShadowEnabled)) return original(c);
    if (!shadow_skipped) {
        original(c);
        std::memcpy(shadow_matrices, host(matrices), sizeof shadow_matrices);
        shadow_matrices_known = true;
        return;
    }
    // drawShadowChrBegin scales them for the characters that follow.
    std::memcpy(host(matrices), shadow_matrices, sizeof shadow_matrices);
    c->r[3] = 1;
    gc_call(c, kSetCullMode);
    c->r[3] = 1, c->r[4] = 1, c->r[5] = 1;
    gc_call(c, kSetZMode);
}

FFCC_NATIVE hle_FfMultVec(gc_ctx* c) {
    const std::uint8_t *m = host(c->r[3]), *v = host(c->r[4]);
    const float32x4_t x = load4(v - 4); // y, z in lanes 2, 3 with x in lane 1
    const float vx = x[1], vy = x[2], vz = x[3];
    float r[3];
    for (int k = 0; k < 3; ++k) {
        const float32x4_t row = load4(m + 16 * k);
        r[k] = std::fma(row[2], vz, float(row[0] * vx)) + (float(row[1] * vy) + row[3]);
    }
    for (int k = 0; k < 3; ++k) stf(c->r[5] + 4 * k, r[k]);
}

// ---- Map pieces outside the view -----------------------------------------------------------------------------------
// The game tests a map's octree nodes against the view, but not the display lists of a node, so more than half of them
// draw nothing. Each list's box comes from its vertices, which stay as loaded but for a few objects'; the test is the one for the nodes
// (CBound::CheckFrustum0, with the matrix COctTree::SetDrawFlag leaves in the tree).
namespace {

struct Piece {
    std::uint32_t list = 0, size = 0, vertices = 0;
    bool boxed = false;
    std::uint8_t stride = 0;
    float center[3], extent[3];
};
constexpr std::uint32_t kMeshEntries = 0xA;
std::unordered_map<std::uint32_t, Piece> pieces; // by draw entry
std::unordered_set<std::uint32_t> moving_vertices;       // blended anew in each frame
std::uint32_t draw_tree = 0;                     // the COctTree being drawn
unsigned nodes_shared = 0, nodes_set = 0, materials_set = 0, last_material = 0;
unsigned pieces_drawn = 0, pieces_skipped = 0, pieces_plain = 0, pieces_free = 0, pieces_only_wide = 0, pieces_only_loaded = 0;

// Strips, fans and so on of a list whose vertices have STRIDE bytes, with the position's 16-bit index first.
template <typename Each> bool walk_list(const std::uint8_t* p, std::uint32_t size, unsigned stride, Each&& each) {
    const std::uint8_t* const end = p + size;
    while (p < end) {
        if (!*p) {
            ++p;
            continue;
        }
        if (*p < 0x80 || *p > 0xbf || end - p < 3) return false;
        const unsigned count = ldh(p + 1);
        p += 3;
        if (static_cast<std::size_t>(end - p) < std::size_t{count} * stride) return false;
        for (unsigned i = 0; i < count; ++i, p += stride)
            if (!each(ldh(p))) return false;
    }
    return true;
}

const Piece& piece(std::uint32_t mesh, std::uint32_t entry) {
    Piece& known = pieces[entry];
    const std::uint32_t size = ldw(entry), list = ldw(entry + 4), vertices = ldw(mesh + 0x2C);
    if (known.list == list && known.size == size && known.vertices == vertices) return known;
    known = {list, size, vertices};
    if (moving_vertices.count(vertices)) return known;
    const unsigned total = ldh(host(mesh));
    // CMaterialMan's formats: 16-bit indices of position, normal, colour and one or two texture coordinates. A longer
    // vertex can also fit when the padding is taken for vertices, never a shorter one.
    for (unsigned stride = 8; stride <= 10 && !known.boxed; stride += 2) {
        float32x4_t low = vdupq_n_f32(INFINITY), high = vdupq_n_f32(-INFINITY);
        bool any = false;
        const bool fits = walk_list(host(list), size, stride, [&](unsigned index) {
            if (index >= total) return false;
            const std::uint32_t at = vertices + index * 12;
            const float32x4_t v = {ldf(at), ldf(at + 4), ldf(at + 8), 0};
            low = vminq_f32(low, v), high = vmaxq_f32(high, v);
            return any = true;
        });
        if (!fits || !any) continue;
        known.boxed = true, known.stride = std::uint8_t(stride);
        for (unsigned i = 0; i < 3; ++i) {
            known.center[i] = (low[i] + high[i]) * 0.5f;
            known.extent[i] = (high[i] - low[i]) * 0.5f;
        }
    }
    return known;
}

struct View {
    float plane[5][4]; // A box wholly on the positive side of one is not seen.
};
View tree_view(std::uint32_t tree) {
    float m[3][4];
    for (unsigned r = 0; r < 3; ++r)
        for (unsigned k = 0; k < 4; ++k) m[r][k] = ldf(tree + 0x0C + (r * 4 + k) * 4);
    View view;
    for (unsigned k = 0; k < 4; ++k) {
        view.plane[0][k] = m[2][k] + m[0][k];
        view.plane[1][k] = m[2][k] - m[0][k];
        view.plane[2][k] = m[2][k] + m[1][k];
        view.plane[3][k] = m[2][k] - m[1][k];
        view.plane[4][k] = m[2][k];
    }
    return view;
}
// The position matrix in use, as GXLoadPosMtxImm got it.
struct {
    float m[3][4];
    unsigned revision = 0;
} loaded_matrix;
constexpr std::uint32_t kGx = 0x803327D0, kGxMatrixIndex = 0x80, kGxProjection = 0x420;
// What the GP itself will show: the matrix loaded and the projection set (__GXData keeps it).
const View* loaded_view() {
    static View view;
    static unsigned revision = 0;
    static std::uint8_t projection[28];
    const std::uint32_t gx = ldw(kGx);
    if (!loaded_matrix.revision || (ldw(gx + kGxMatrixIndex) & 0x3f)) return nullptr;
    const std::uint8_t* const set = host(gx + kGxProjection);
    if (revision == loaded_matrix.revision && !std::memcmp(projection, set, sizeof projection)) return &view;
    revision = loaded_matrix.revision;
    std::memcpy(projection, set, sizeof projection);
    const bool flat = ldw(gx + kGxProjection) == 1;
    const auto& m = loaded_matrix.m;
    for (unsigned axis = 0; axis < 2; ++axis) {
        const float scale = ldf(gx + kGxProjection + 4 + axis * 8), shift = ldf(gx + kGxProjection + 8 + axis * 8);
        for (unsigned k = 0; k < 4; ++k) {
            const float at = scale * m[axis][k] + (flat ? (k == 3 ? shift : 0) : shift * m[2][k]);
            const float w = flat ? (k == 3 ? 1.0f : 0.0f) : -m[2][k];
            view.plane[axis * 2][k] = at - w;
            view.plane[axis * 2 + 1][k] = -at - w;
        }
    }
    for (unsigned k = 0; k < 4; ++k) view.plane[4][k] = m[2][k];
    return &view;
}
bool seen(const View& view, const Piece& p) {
    if (!p.boxed) return true;
    for (const auto& n : view.plane) {
        const float middle = n[0] * p.center[0] + n[1] * p.center[1] + n[2] * p.center[2] + n[3];
        const float reach = std::fabs(n[0]) * p.extent[0] + std::fabs(n[1]) * p.extent[1] + std::fabs(n[2]) * p.extent[2];
        if (middle > reach + 0.01f * std::fabs(middle)) return false;
    }
    return true;
}
bool cull_map() {
    static const bool on = !std::getenv("FFCC_DRAW_ALL");
    return on;
}

} // namespace

// CMapMesh::ReadOtmMesh
FFCC_NATIVE wrap_FfReadMesh(gc_ctx* c, gc_func original) {
    ++object_epoch;
    pieces.clear();
    moving_vertices.clear();
    original(c);
}
// COctTree::Draw and DrawCharaShadow
FFCC_NATIVE wrap_FfTreeDraw(gc_ctx* c, gc_func original) {
    draw_tree = c->r[3];
    original(c);
    draw_tree = 0;
}
// COctTree::DrawTypeMeshFlag_r and DrawCharaShadowTypeMeshFlag_r. For each node the game sets the lights and shadows that
// reach it and draws its pieces. Here a node without a piece in view sets nothing, and neighbours reached by the same
// lights and shadows share what the first one set, as the pieces of a node do.
constexpr std::uint32_t kNodeChildren = 0x1C, kNodeCount = 0x3C, kNodeFirst = 0x3E, kNodeFlags = 0x40, kNodeLights = 0x44,
                        kNodeShadows = 0x48, kDrawMesh = 0x80027918;
struct TreeWalk {
    gc_ctx* c;
    gc_func original;
    std::uint32_t tree, mesh, entries;
    bool lit, set = false;
    std::uint32_t lights = 0, shadows = 0;

    bool in_view(std::uint32_t node) const {
        const View* const loaded = loaded_view();
        const View view = loaded ? *loaded : tree_view(tree);
        const unsigned count = ldh(host(node + kNodeCount)), first = ldh(host(node + kNodeFirst));
        for (unsigned i = 0; i < count; ++i) {
            const std::uint32_t entry = entries + (first + i) * 16;
            if (ldw(entry) && seen(view, piece(mesh, entry))) return true;
        }
        pieces_skipped += count;
        return false;
    }
    void draw(std::uint32_t node) {
        if (lit && set && ldw(node + kNodeLights) == lights && ldw(node + kNodeShadows) == shadows) {
            c->r[3] = mesh, c->r[4] = ldh(host(node + kNodeFirst)), c->r[5] = ldh(host(node + kNodeCount)), c->lr = 0;
            gc_call(c, kDrawMesh);
            ++nodes_shared;
            return;
        }
        set = true, lights = ldw(node + kNodeLights), shadows = ldw(node + kNodeShadows);
        const std::uint32_t child = ldw(node + kNodeChildren);
        stw(node + kNodeChildren, 0); // This one alone: the walk is below.
        c->r[3] = tree, c->r[4] = node, c->lr = 0;
        original(c);
        stw(node + kNodeChildren, child);
        ++nodes_set;
    }
    void walk(std::uint32_t node) {
        if (ldh(host(node + kNodeCount)) && (ldw(node + kNodeFlags) & 1) && in_view(node)) draw(node);
        for (unsigned i = 0; i < 8; ++i) {
            const std::uint32_t child = ldw(node + kNodeChildren + i * 4);
            if (!child) return;
            walk(child);
        }
    }
};
void walk_tree(gc_ctx* c, gc_func original, bool lit) {
    const std::uint32_t tree = c->r[3], node = c->r[4], lr = c->lr;
    static const bool on = !std::getenv("FFCC_NO_TREE_WALK");
    if (!cull_map() || !on || tree != draw_tree) {
        original(c);
        return;
    }
    const std::uint32_t mesh = ldw(ldw(tree + 8) + 0x0C);
    TreeWalk{c, original, tree, mesh, ldw(mesh + 0x40), lit}.walk(node);
    c->lr = lr;
}
FFCC_NATIVE wrap_FfTreeNode(gc_ctx* c, gc_func original) { walk_tree(c, original, true); }
FFCC_NATIVE wrap_FfTreeNodeShadow(gc_ctx* c, gc_func original) { walk_tree(c, original, false); }
// GXLoadPosMtxImm
FFCC_NATIVE hle_FfLoadPosMtx(gc_ctx* c) {
    const std::uint8_t* const matrix = host(c->r[3]);
    const std::uint32_t id = c->r[4];
    if (!id) {
        for (unsigned i = 0; i < 3; ++i)
            vst1q_f32(loaded_matrix.m[i], vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(matrix + i * 16))));
        ++loaded_matrix.revision;
    }
    std::uint8_t* const to = gc_gp.bytes + gc_gp.fill;
    const std::uint32_t address = __builtin_bswap32(0xB0000 | (id << 2));
    to[0] = 0x10;
    std::memcpy(to + 1, &address, 4);
    std::memcpy(to + 5, matrix, 48);
    gc_gp.fill += 53;
    if (gc_gp.fill >= GC_GATHER_BATCH) gc_gather_burst();
}
// CMapMesh::Draw, of the map's objects
FFCC_NATIVE wrap_FfMeshDraw(gc_ctx* c, gc_func original) {
    const std::uint32_t mesh = c->r[3], entries = ldw(mesh + 0x40);
    const unsigned count = ldh(host(mesh + kMeshEntries));
    const View* const view = cull_map() ? loaded_view() : nullptr;
    std::uint32_t hidden[64][2];
    unsigned n = 0;
    if (view)
        for (unsigned i = 0; i < count && n < 64; ++i) {
            const std::uint32_t entry = entries + i * 16, size = ldw(entry);
            if (!size || seen(*view, piece(mesh, entry))) continue;
            hidden[n][0] = entry, hidden[n++][1] = size;
            stw(entry, 0);
        }
    original(c);
    for (unsigned i = 0; i < n; ++i) stw(hidden[i][0], hidden[i][1]);
    pieces_free += count - n;
    pieces_skipped += n;
}
// CMapMesh::DrawMesh and DrawMeshCharaShadow
FFCC_NATIVE wrap_FfDrawMesh(gc_ctx* c, gc_func original) {
    const std::uint32_t mesh = c->r[3], first = c->r[4] & 0xffff, count = c->r[5] & 0xffff, lr = c->lr;
    if (!cull_map() || !draw_tree) {
        original(c);
        return;
    }
    const std::uint32_t entries = ldw(mesh + 0x40);
    const View* const loaded = loaded_view();
    const View view = loaded ? *loaded : tree_view(draw_tree);
#ifdef FFCC_TEST_HOOKS
    if (loaded) {
        const View wide = tree_view(draw_tree);
        for (unsigned i = 0; i < count; ++i) {
            const std::uint32_t entry = entries + (first + i) * 16;
            if (!ldw(entry)) continue;
            const Piece& p = piece(mesh, entry);
            pieces_only_wide += seen(wide, p) && !seen(view, p);
            pieces_only_loaded += !seen(wide, p) && seen(view, p);
        }
    }
#endif
    for (unsigned i = 0; i < count;) {
        const auto drawn = [&](unsigned k) {
            const std::uint32_t entry = entries + (first + k) * 16;
            if (!ldw(entry)) return false;
            const Piece& p = piece(mesh, entry);
            if (!p.boxed) ++pieces_plain;
            return seen(view, p);
        };
        if (!drawn(i)) {
            ++i, ++pieces_skipped;
            continue;
        }
        unsigned end = i + 1;
        while (end < count && drawn(end) && !checking()) ++end;
        c->r[3] = mesh, c->r[4] = first + i, c->r[5] = end - i, c->lr = lr;
        original(c);
        if (checking()) { // The vertex descriptor the material has set: with a second texture coordinate or not.
            static unsigned same[2];
            const Piece& p = piece(mesh, entries + (first + i) * 16);
            if (p.boxed) checked("map vertex size", p.stride == (ldw(ldw(kGx) + 0x18) & 0xC ? 10 : 8), same);
        }
        pieces_drawn += end - i;
        for (; i < end; ++i) {
            const unsigned m = ldh(host(entries + (first + i) * 16 + 8));
            materials_set += m != last_material;
            last_material = m;
        }
    }
#ifdef FFCC_TEST_HOOKS
    static unsigned since = 0;
    if (frame >= since + 300) {
        unsigned plain = 0;
        for (const auto& [at, p] : pieces) plain += !p.boxed;
        const float f = 1.0f / float(frame - since);
        gcrt::log("natives: nodes in a frame: %.1f set, %.1f shared; %.0f material changes\n", nodes_set * f, nodes_shared * f, materials_set * f);
        nodes_set = nodes_shared = materials_set = 0;
        gcrt::log("natives: pieces in a frame only the tree's view shows: %.1f, only the loaded one: %.1f\n", pieces_only_wide * f, pieces_only_loaded * f);
        pieces_only_wide = pieces_only_loaded = 0;
        gcrt::log("natives: map pieces in a frame: %.0f drawn (%.0f without a box), %.0f skipped, %.0f of objects; %zu known, %u without a box\n",
                  pieces_drawn * f, pieces_plain * f, pieces_skipped * f, pieces_free * f, pieces.size(), plain);
        pieces_drawn = pieces_skipped = pieces_free = pieces_plain = 0;
        since = frame;
    }
#endif
}

// ---- Fur -----------------------------------------------------------------------------------------------------------
// CChara::CModel::DrawFur draws each furry display list as up to eight shells, each a little further along the normals, and
// writes every vertex of every shell itself. The rest of the function is left as it is; it runs with the lists' sizes at
// zero, and as it loads a shell's texture that shell's vertices are written here.
namespace {
void write_fifo(const std::uint8_t* from, std::size_t size) {
    while (size) {
        const std::size_t part = std::min<std::size_t>(size, sizeof gc_gp.bytes - gc_gp.fill);
        std::memcpy(gc_gp.bytes + gc_gp.fill, from, part);
        gc_gp.fill += part, from += part, size -= part;
        if (gc_gp.fill >= GC_GATHER_BATCH) gc_gather_burst();
    }
}
constexpr std::uint32_t kFurTextures = 0x8032DDD0; // one of 0x4000 bytes for each shell
constexpr unsigned kNoLayer = ~0u;
struct FurList {
    std::uint32_t positions, normals, data, size;
    bool ours;
};
struct {
    std::vector<FurList> lists;
    std::size_t next = 0;
    unsigned layer = 0;
    float length = 0, position_scale = 1, normal_scale = 1;
    bool on = false;
    struct Strip {
        unsigned primitive, first, count;
    };
    std::vector<Strip> strips;
    std::vector<float32x4_t> position, normal;
    std::vector<std::uint32_t> indices;
    std::vector<std::uint8_t> bytes;
} fur;

// The primitives of a list; false for what the game's own loop does not expect either.
bool fur_strips(const FurList& list) {
    fur.strips.clear(), fur.indices.clear(), fur.position.clear(), fur.normal.clear();
    const std::uint8_t *p = host(list.data), *const end = p + list.size;
    const std::uint8_t *const positions = host(list.positions), *const normals = host(list.normals);
    const auto vector = [](const std::uint8_t* at, float scale) {
        std::uint64_t raw = 0;
        std::memcpy(&raw, at, 6);
        const int16x4_t v = vreinterpret_s16_u8(vrev16_u8(vcreate_u8(raw)));
        return vmulq_n_f32(vcvtq_f32_s32(vmovl_s16(v)), scale);
    };
    while (p != end) {
        const unsigned primitive = p[0] & 0xF8;
        if (!primitive) return true;
        if ((primitive != 0x90 && primitive != 0x98) || end - p < 3) return false;
        const unsigned count = ldh(p + 1);
        p += 3;
        if (static_cast<std::size_t>(end - p) < std::size_t{count} * 8) return false;
        fur.strips.push_back({primitive, unsigned(fur.indices.size()), count});
        for (unsigned i = 0; i < count; ++i, p += 8) {
            fur.position.push_back(vector(positions + ldh(p) * 6, fur.position_scale));
            fur.normal.push_back(vector(normals + ldh(p + 2) * 6, fur.normal_scale));
            std::uint32_t tail; // the indices of the normal and the texture coordinate, as they are
            std::memcpy(&tail, p + 2, 2), std::memcpy(reinterpret_cast<std::uint8_t*>(&tail) + 2, p + 6, 2);
            fur.indices.push_back(tail);
        }
    }
    return true;
}
void fur_shell(gc_ctx* c, unsigned layer) {
    const bool first = fur.layer == kNoLayer || layer <= fur.layer;
    if (fur.layer != kNoLayer && first) ++fur.next;
    fur.layer = layer;
    if (fur.next >= fur.lists.size()) return;
    const FurList& list = fur.lists[fur.next];

    if (!list.ours) return;
    if (first) fur_strips(list);
    const float32x4_t length = vdupq_n_f32(float(layer) * 0.125f * fur.length);
    const std::uint32_t lr = c->lr;
    fur.bytes.resize(fur.indices.size() * 16 + fur.strips.size() * 3);
    std::uint8_t* to = fur.bytes.data();
    for (const auto& strip : fur.strips) {
        if (&strip == fur.strips.data() || !ldw(ldw(kGx))) { // GXBegin has the pending state to send.
            write_fifo(fur.bytes.data(), to - fur.bytes.data());
            to = fur.bytes.data();
            c->r[3] = strip.primitive, c->r[4] = 0, c->r[5] = strip.count, c->lr = 0;
            gc_call(c, 0x801A13A8);
        } else {
            to[0] = std::uint8_t(strip.primitive), to[1] = std::uint8_t(strip.count >> 8), to[2] = std::uint8_t(strip.count);
            to += 3;
        }
        for (unsigned i = strip.first; i < strip.first + strip.count; ++i, to += 16) {
            const float32x4_t v = vfmaq_f32(fur.position[i], fur.normal[i], length);
            const uint32x4_t raw = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_f32(v)));
            vst1q_u8(to, vreinterpretq_u8_u32(vsetq_lane_u32(fur.indices[i], raw, 3)));
        }
    }
    write_fifo(fur.bytes.data(), to - fur.bytes.data());
    c->lr = lr;
}
void draw_fur(gc_ctx* c, gc_func original) {
    const std::uint32_t model = c->r[3], view = c->r[4], shadow = c->r[5], lr = c->lr, sp = c->r[1];
    const std::uint32_t data = ldw(model + 0xA4), set = ldw(data + 0x24), meshes = ldw(data + 0x0C), visible = ldw(model + 0x98);
    // How far away the model is, in the game's own functions.
    const std::uint32_t at = sp - 0x40;
    for (unsigned k = 0; k < 3; ++k) stw(at + k * 4, ldw(model + 0x14 + k * 16));
    c->r[1] = sp - 0x80, c->lr = 0;
    c->r[3] = view, c->r[4] = at, c->r[5] = at + 0x10;
    gc_call(c, 0x801852D8); // PSMTXMultVec
    float depth = 0;
    if (ldf(at + 0x18) < -1) {
        c->r[3] = 0, c->r[4] = 0x802677FC, c->r[5] = at + 0x10, c->r[6] = at + 0x20;
        gc_call(c, 0x8001A024); // CMath::MTX44MultVec4
        depth = -ldf(at + 0x28) / ldf(at + 0x2C);
    }
    const float scale = ldf(model + 0x110);
    fur.length = std::fma(scale, 1 - depth, scale);
    fur.position_scale = std::ldexp(1.0f, -int(ldw(data + 0x34) & 0x3f)), fur.normal_scale = std::ldexp(1.0f, -int(ldw(data + 0x38) & 0x3f));
    // The lists in the order the function takes them.
    fur.lists.clear(), fur.next = 0, fur.layer = kNoLayer;
    std::vector<std::array<std::uint32_t, 2>> sizes;
    std::uint32_t mesh = ldw(model + 0xAC);
    for (unsigned k = 0; k < meshes; ++k, mesh += 0x14) {
        const std::uint32_t positions = ldw(mesh + 0x0C);
        if (!positions || !(visible >> (k & 31) & 1)) continue;
        const std::uint32_t own = ldw(mesh + 8), count = ldw(own + 0x4C);
        std::uint32_t list = ldw(own + 0x50);
        for (unsigned i = 0; i < count; ++i, list += 12) {
            const std::uint32_t material = ldw(ldw(set + 8 + 0x10) + ldh(host(list + 8)) * 4);
            if (!gc_ld8(gc_mem, material + 0xA7)) continue;
            const std::uint32_t bytes = ldw(list + 4);
            if (gc_ld8(gc_mem, bytes) & 7) continue;
            FurList entry{positions, ldw(mesh + 0x10), bytes, ldw(list), false};
            if (entry.size && fur_strips(entry)) {
                entry.ours = true;
                sizes.push_back({list, entry.size});
            }
            fur.lists.push_back(entry);
        }
    }
    for (const auto& [list, size] : sizes) stw(list, 0);
    c->r[1] = sp, c->lr = lr, c->r[3] = model, c->r[4] = view, c->r[5] = shadow;
    fur.on = true;
    original(c);
    fur.on = false;
    for (const auto& [list, size] : sizes) stw(list, size);
}
struct Tap final : gcrt::GatherPipe {
    gcrt::GatherPipe* const inner = gcrt::gather_pipe();
    std::vector<std::uint8_t> seen;
    bool forward;
    std::uint32_t before = gc_gp.fill;
    explicit Tap(bool forward) : forward(forward) { gcrt::set_gather_pipe(this); }
    ~Tap() override { gcrt::set_gather_pipe(inner); }
    void burst(const std::uint8_t* bytes, std::size_t count) override {
        seen.insert(seen.end(), bytes, bytes + count * 32);
        if (forward) inner->burst(bytes, count);
    }
    void set_cpu_fifo(std::uint32_t a, std::uint32_t b, std::uint32_t d) override { inner->set_cpu_fifo(a, b, d); }
    std::uint32_t write_pointer() override { return inner->write_pointer(); }
    std::vector<std::uint8_t> stream() {
        seen.insert(seen.end(), gc_gp.bytes, gc_gp.bytes + gc_gp.fill);
        return {seen.begin() + before, seen.end()};
    }
};
} // namespace
// GXLoadTexObj
FFCC_NATIVE wrap_FfLoadTexObj(gc_ctx* c, gc_func original) {
    const bool shell = fur.on && c->lr == 0x800E2840;
    const std::uint32_t image = shell ? (ldw(c->r[3] + 0x0C) & 0x1FFFFF) << 5 : 0;
    original(c);
    if (shell) fur_shell(c, ((image - ldw(kFurTextures)) & 0x1FFFFFF) / 0x4000);
}
FFCC_NATIVE wrap_FfFur(gc_ctx* c, gc_func original) {
    static const bool off = std::getenv("FFCC_NO_FUR_NATIVE") != nullptr;
    if (off || !(gc_ld8(gc_mem, c->r[3] + 0x10C) & 0x40)) return original(c);
    if (!checking()) return draw_fur(c, original);
    const std::uint32_t args[4] = {c->r[3], c->r[4], c->r[5], c->lr};
    const auto again = [&] { c->r[3] = args[0], c->r[4] = args[1], c->r[5] = args[2], c->lr = args[3]; };
    { Tap real(true); original(c); }
    const auto pipe = gc_gp;
    std::vector<std::uint8_t> mine, theirs;
    { Tap tap(false); again(), draw_fur(c, original); mine = tap.stream(); }
    { Tap tap(false); again(), original(c); theirs = tap.stream(); }
    gc_gp = pipe;
    for (auto* v : {&mine, &theirs}) // The SDK gives out regions of texture memory in turn.
        for (std::size_t i = 0; i + 5 <= v->size(); ++i)
            if ((*v)[i] == 0x61 && ((*v)[i + 1] & 0xDF) >= 0x8C && ((*v)[i + 1] & 0xDF) <= 0x93) std::memset(&(*v)[i + 2], 0, 3);
    static unsigned count[2];
    checked("fur", mine == theirs, count);
    static unsigned shown = 0;
    if (mine != theirs && shown++ < 3) {
        std::size_t k = 0;
        while (k < mine.size() && k < theirs.size() && mine[k] == theirs[k]) ++k;
        gcrt::log("natives: fur: %zu and %zu bytes, first difference at %zu, length %g\n", mine.size(), theirs.size(), k, fur.length);
    }
}

// ---- End of a frame ------------------------------------------------------------------------------------------------
// Flip ends a frame by waiting for the GP to finish it, which a console's GP nearly has. Here the GX thread still has a
// good part of it, so Flip only queues the mark and the next frame's logic runs meanwhile. The wait comes later: before
// another mark is queued, and before the characters' vertices of the finished frame are overwritten.
// CGraphicPcs::drawWait, the draw step before Flip's, needs none.
bool lockstep() {
    static const bool on = std::getenv("FFCC_LOCKSTEP") != nullptr;
    return on;
}
constexpr std::uint32_t kFlipQueues = 0x800190A4, kFlipWaits = 0x800190A8;
bool frame_queued = false;
void finish_frame(gc_ctx* c) {
    if (!frame_queued) return;
    frame_queued = false;
    std::uint32_t saved[13];
    const std::uint32_t lr = c->lr, ctr = c->ctr;
    std::memcpy(saved, c->r, sizeof saved);
    c->lr = 0;
    gc_call(c, 0x801A0F1C); // GXWaitDrawDone
    std::memcpy(c->r, saved, sizeof saved);
    c->lr = lr, c->ctr = ctr;
}
FFCC_NATIVE wrap_FfSetDrawDone(gc_ctx* c, gc_func original) {
    const bool flip = c->lr == kFlipQueues;
    finish_frame(c);
    original(c);
    if (!flip) return;
    ++frame, ++object_epoch;
    frame_queued = !lockstep();
}
FFCC_NATIVE wrap_FfWaitForDrawDone(gc_ctx* c, gc_func original) {
    if (c->lr == kFlipWaits && frame_queued) return;
    original(c);
}
// CGraphic::_WaitDrawDone
FFCC_NATIVE wrap_FfWaitDrawDone(gc_ctx* c, gc_func original) {
    constexpr std::uint32_t kDrawWait = 0x80047348, kDrawWaitSize = 0x34;
    if (!lockstep() && c->lr - kDrawWait < kDrawWaitSize) return;
    original(c);
}
// The game's own code flushes what it wrote for the GP; the SDK's audio code does too.
FFCC_NATIVE wrap_FfFlush(gc_ctx* c, gc_func original) {
    if (c->lr < 0x80170000) finish_frame(c);
    original(c);
}
// CGraphic::Flip holds a frame for two retraces from the one before. A late frame then pushes back all that follow, so
// the average stays under 30 a second even when most frames are quick enough. Counting from when the late frame was
// due lets the next ones make up for it, up to KEEP retraces.
FFCC_NATIVE wrap_FfFlip(gc_ctx* c, gc_func original) {
    constexpr std::uint32_t last_retrace = 0x80236FFC, keep = 2;
    static const bool on = !std::getenv("FFCC_NO_CATCH_UP");
    const std::uint32_t before = ldw(last_retrace);
    original(c);
    const std::uint32_t now = ldw(last_retrace), late = now - (before + 2);
    if (on && late && late < 0x80000000u) stw(last_retrace, now - std::min(late, keep));
#ifdef FFCC_TEST_HOOKS
    test_frame();
#endif
}
// CGraphic::RenderDOF
FFCC_NATIVE wrap_FfDof(gc_ctx* c, gc_func original) {
    static const bool off = std::getenv("FFCC_NO_DOF") != nullptr;
    if (!off) original(c);
}

// ---- Small functions the game calls thousands of times in a frame -----------------------------------------------------
// CBound::CheckFrustum0(float): all eight corners at once.
namespace {
void check_frustum(gc_ctx* c) {
    constexpr std::uint32_t kEye = 0x8023B4FC, kView = 0x8023B508;
    const std::uint32_t bound = c->r[3];
    const std::uint8_t* const b = host(bound);
    const float32x4_t low = load4(b), high = vextq_f32(load4(b + 8), load4(b + 8), 1), eye = load4(host(kEye));
    const uint32x4_t in = vandq_u32(vcleq_f32(eye, high), vcgeq_f32(eye, low));
    if (in[0] & in[1] & in[2]) {
        c->r[3] = 1;
        return;
    }
    // Corners in the order z, y, x of the game's loops; PSMTXMultVec's order of operations.
    const float32x4_t x[2] = {vdupq_laneq_f32(low, 0), vdupq_laneq_f32(high, 0)};
    const float32x4_t y = {low[1], low[1], high[1], high[1]}, z = {low[2], high[2], low[2], high[2]};
    float32x4_t t[2][3];
    for (int r = 0; r < 3; ++r) {
        const float32x4_t row = load4(host(kView) + 16 * r);
        const float32x4_t rest = vaddq_f32(vmulq_laneq_f32(y, row, 1), vdupq_laneq_f32(row, 3));
        for (int k = 0; k < 2; ++k) t[k][r] = vaddq_f32(vfmaq_laneq_f32(vmulq_laneq_f32(x[k], row, 0), z, row, 2), rest);
    }
    float farthest = -999999995904.0f;
    std::uint32_t inside = 0xF, outside = 0;
    for (int k = 0; k < 2; ++k) {
        const float32x4_t tx = t[k][0], ty = t[k][1], tz = t[k][2], minus = vnegq_f32(tz);
        farthest = std::max(farthest, vmaxvq_f32(tz));
        const auto bit = [](uint32x4_t mask, std::uint32_t v) { return vandq_u32(mask, vdupq_n_u32(v)); };
        const uint32x4_t right = vcgtq_f32(tx, minus), up = vcgtq_f32(ty, minus);
        uint32x4_t m = bit(vcgtq_f32(tz, vdupq_n_f32(0)), 0x10);
        m = vorrq_u32(m, vorrq_u32(bit(right, 1), bit(vbicq_u32(vcltq_f32(tx, tz), right), 2)));
        m = vorrq_u32(m, vorrq_u32(bit(up, 4), bit(vbicq_u32(vcltq_f32(ty, tz), up), 8)));
        for (int i = 0; i < 4; ++i) inside &= m[i], outside |= m[i];
    }
    c->r[3] = farthest < float(c->f[1]) || inside ? 0 : outside ? 1 : 2;
}
} // namespace
FFCC_NATIVE wrap_FfCheckFrustum0(gc_ctx* c, gc_func original) {
    const std::uint32_t bound = c->r[3];
    const double far = c->f[1];
    check_frustum(c);
    if (!checking()) return;
    static unsigned count[2];
    const std::uint32_t mine = c->r[3];
    c->r[3] = bound, c->f[1] = far;
    original(c);
    checked("frustum", mine == c->r[3], count);
}

// CGBaseObj::GetCID, a virtual function that returns a constant.
namespace {
unsigned object_class(gc_ctx* c, std::uint32_t object) {
    const std::uint32_t function = ldw(ldw(object + 0x48) + 0x0C), first = ldw(function);
    if (first >> 16 == 0x3860 && ldw(function + 4) == 0x4E800020) return first & 0xFFFF; // li r3, N; blr
    c->r[3] = object;
    gc_call(c, function);
    return c->r[3] & 0xFFFF;
}
// CGObject::objectCollision and hit compare each object with every other one, nearly always too far away to matter. The
// search skips those, so the callers' loops see only the others.
constexpr std::uint32_t kPosition = 0x15C, kGroundOffset = 0x104, kFacing = 0x1A8, kBodyOffset = 0x148, kNearRadius = 0x158,
                        kCollisionMask = 0x1C0;
double sine(double x, int quarter);
std::uint32_t hitting = 0; // the object whose hit() runs
struct Nearby {
    enum { any, bodies, weapons } kind = any;
    std::uint32_t self = 0;
    float32x4_t at{};
    float radius = 0;

    Nearby(const gc_ctx* c, std::uint32_t lr) {
        if (lr - 0x800807C0 < 0x4F4) { // objectCollision, whose frame holds the object and its capsule's position
            kind = bodies, self = ldw(c->r[1] + 0x48), at = load4(host(c->r[1] + 0x58));
        } else if (lr - 0x8007F87C < 0x2E4 && hitting) {
            kind = weapons, self = hitting, at = load4(host(self + kPosition));
        } else {
            return;
        }
        radius = ldf(self + kNearRadius);
    }
    bool skips(std::uint32_t other) const {
        if (kind == any) return false;
        const std::uint32_t mask = ldw(other + kCollisionMask);
        float32x4_t to = load4(host(other + kPosition));
        if (kind == bodies) {
            if (!(ldw(self + kCollisionMask) & 0xE) || !(mask & 0xE)) return true;
            to = vaddq_f32(to, load4(host(other + kGroundOffset)));
            if (const float out = ldf(other + kBodyOffset)) {
                const float32x4_t d = vsubq_f32(at, to), q = vmulq_f32(d, d);
                const float reach = radius + ldf(other + kNearRadius), most = (reach + std::fabs(out)) * 1.001f + 0.1f;
                if (reach >= 0 && q[0] + q[1] + q[2] > most * most) return true; // Whichever way it faces.
                const double facing = ldf(other + kFacing);
                to = vaddq_f32(to, float32x4_t{-out * float(sine(facing, 0)), 0, -out * float(sine(facing, 1)), 0});
            }
        } else if (!(mask & 0x80000) || self == other) {
            return true;
        }
        const float32x4_t d = vsubq_f32(at, to), q = vmulq_f32(d, d);
        const float reach = radius + ldf(other + kNearRadius);
        return q[0] + q[1] + q[2] > reach * reach * 1.001f + 0.01f && reach >= 0;
    }
};
// CFlatRuntime2::FindG*ObjFirst and Next, from OBJECT on.
void find_object(gc_ctx* c, std::uint32_t runtime, std::uint32_t object, unsigned kind, const Nearby& nearby) {
    const std::uint32_t end = runtime + 0x8CC;
    for (; object != end; object = ldw(object + 0x24)) {
        const std::uint8_t* const o = host(object);
        if (o[0x14] & 0x80 || o[0x38] & 0xC0) continue;
        if ((object_class(c, object) & kind) != kind || (kind == 5 && nearby.skips(object))) continue;
        c->r[3] = object;
        return;
    }
    c->r[3] = 0;
}
// objectCollision's test, in the guest's functions.
bool far_object(gc_ctx* c, const Nearby& nearby, std::uint32_t other) {
    if (!(ldw(other + kCollisionMask) & 0xE) || !(ldw(nearby.self + kCollisionMask) & 0xE)) return true;
    const std::uint32_t sp = c->r[1], keep = c->r[3], lr = c->lr, at = sp - 0x40;
    c->r[1] = sp - 0x80, c->lr = 0;
    const float out = ldf(other + kBodyOffset);
    const double facing = ldf(other + kFacing);
    stf(at, ldf(other + kPosition) + ldf(other + kGroundOffset) + out * -float(std::sin(facing)));
    stf(at + 4, ldf(other + kPosition + 4) + ldf(other + kGroundOffset + 4));
    stf(at + 8, ldf(other + kPosition + 8) + ldf(other + kGroundOffset + 8) + out * -float(std::cos(facing)));
    c->r[3] = at, c->r[4] = sp + 0x58;
    gc_call(c, 0x80185DB4); // PSVECDistance
    c->r[1] = sp, c->r[3] = keep, c->lr = lr;
    const float distance = float(c->f[1]);
    return distance == 0 || nearby.radius + ldf(other + kNearRadius) < distance;
}
void find_checked(gc_ctx* c, gc_func original, std::uint32_t object, unsigned kind) {
    const std::uint32_t runtime = c->r[3], from = c->r[4], lr = c->lr;
    find_object(c, runtime, object, kind, Nearby(c, c->lr));
    if (!checking()) return;
    static unsigned count[2];
    const std::uint32_t mine = c->r[3];
    const Nearby nearby(c, lr);
    for (;;) {
        c->r[3] = runtime, c->r[4] = from, c->lr = lr;
        original(c);
        if (!c->r[3] || !nearby.skips(c->r[3])) break;
        // What the caller would have done with it: nothing, by the game's own arithmetic.
        static unsigned far[2];
        if (nearby.kind == Nearby::bodies) checked("far object", far_object(c, nearby, c->r[3]), far);
        const std::uint32_t next = c->r[3];
        find_object(c, runtime, ldw(next + 0x24), kind, Nearby(c, 0));
        if (!c->r[3] || !nearby.skips(c->r[3])) break;
        c->r[3] = 0;
        find_object(c, runtime, ldw(next + 0x24), kind, nearby);
        break;
    }
    checked("find object", mine == c->r[3], count);
}
} // namespace
FFCC_NATIVE wrap_FfHit(gc_ctx* c, gc_func original) {
    const std::uint32_t before = hitting;
    hitting = c->r[3];
    original(c);
    hitting = before;
}
#define FFCC_FIND(NAME, KIND)                                                                                          \
    FFCC_NATIVE wrap_FfNext##NAME(gc_ctx* c, gc_func original) { find_checked(c, original, ldw(c->r[4] + 0x24), KIND); }      \
    FFCC_NATIVE wrap_FfFirst##NAME(gc_ctx* c, gc_func original) { find_checked(c, original, ldw(ldw(c->r[3] + 0x8CC + 0x24) + 0x24), KIND); }
FFCC_FIND(Obj, 5)
FFCC_FIND(Quad, 3)
FFCC_FIND(Mon, 0xAD)
FFCC_FIND(Item, 0x1D)

// The library's sin and cos, fdlibm's in double precision.
namespace {
double kernel_sin(double x, double z) {
    return x + z * x * (-1.66666666666666324348e-01 + z * (8.33333333332248946124e-03 + z * (-1.98412698298579493134e-04 +
                        z * (2.75573137070700676789e-06 + z * (-2.50507602534068634195e-08 + z * 1.58969099521155010221e-10)))));
}
double kernel_cos(double z) {
    return 1 - (0.5 * z - z * z * (4.16666666666666019037e-02 + z * (-1.38888888888741095749e-03 + z * (2.48015872894767294178e-05 +
                          z * (-2.75573143513906633035e-07 + z * (2.08757232129817482790e-09 + z * -1.13596475577881948265e-11))))));
}
double sine(double x, int quarter) {
    if (!(std::fabs(x) < 1e5)) return quarter ? std::cos(x) : std::sin(x);
    const double n = std::nearbyint(x * 6.36619772367581382433e-01);
    const double y = (x - n * 1.57079632673412561417e+00) - n * 6.07710050650619224932e-11;
    const int k = (static_cast<int>(n) + quarter) & 3;
    const double z = y * y, v = k & 1 ? kernel_cos(z) : kernel_sin(y, z);
    return k & 2 ? -v : v;
}
} // namespace
void sine_checked(gc_ctx* c, gc_func original, int quarter) {
    const double x = c->f[1], mine = sine(x, quarter);
    if (checking()) {
        static unsigned count[2];
        original(c);
        checked("sine", float(mine) == float(c->f[1]) || std::fabs(mine - c->f[1]) < 1e-12, count);
    }
    c->f[1] = c->ps1[1] = mine;
}
FFCC_NATIVE wrap_FfSin(gc_ctx* c, gc_func original) { sine_checked(c, original, 0); }
FFCC_NATIVE wrap_FfCos(gc_ctx* c, gc_func original) { sine_checked(c, original, 1); }

// CMapObj::Calc blends the vertices of animated map objects, water above all, one by one.
namespace {
constexpr std::uint32_t kKeyFrameRuns = 4;
bool blend_vertices(gc_ctx* c, std::uint32_t object, std::uint32_t mime) {
    constexpr std::uint32_t kGet = 0x80033814; // CMapKeyFrame::Get(int&, int&, float&)
    const std::uint32_t count = ldw(mime + 0x10), to = ldw(ldw(object + 0x0C) + 0x2C), lists = ldw(mime + 0x0C);
    if (!count || count > 0xFFFF) return false;
    const std::uint32_t sp = c->r[1], lr = c->lr, out = sp - 0x20;
    c->r[1] = sp - 0x40;
    c->r[3] = mime + 0x14, c->r[4] = out, c->r[5] = out + 4, c->r[6] = out + 8;
    c->lr = 0;
    gc_call(c, kGet);
    c->r[1] = sp, c->lr = lr;
    const std::uint8_t* const from = host(ldw(lists + ldw(out) * 4));
    std::uint8_t* const at = host(to);
    const std::uint32_t floats = count * 3;
    if (!c->r[3]) {
        std::memcpy(at, from, floats * 4);
        return true;
    }
    const std::uint8_t* const next = host(ldw(lists + ldw(out + 4) * 4));
    const float by = ldf(out + 8);
    std::uint32_t i = 0;
    for (; i + 4 <= floats; i += 4) {
        __builtin_prefetch(from + i * 4 + 192), __builtin_prefetch(next + i * 4 + 192);
        const float32x4_t a = load4(from + i * 4), d = vsubq_f32(load4(next + i * 4), a);
        vst1q_u8(at + i * 4, vrev32q_u8(vreinterpretq_u8_f32(vaddq_f32(a, vmulq_n_f32(d, by)))));
    }
    for (; i < floats; ++i) {
        const auto get = [&](const std::uint8_t* p) {
            std::uint32_t v;
            std::memcpy(&v, p + i * 4, 4);
            return gc_u2f(__builtin_bswap32(v));
        };
        const float a = get(from), d = get(next) - a, r = a + float(d * by);
        const std::uint32_t v = __builtin_bswap32(gc_f2u(r));
        std::memcpy(at + i * 4, &v, 4);
    }
    return true;
}
} // namespace
FFCC_NATIVE wrap_FfMapObjCalc(gc_ctx* c, gc_func original) {
    const std::uint32_t object = c->r[3], attribute = ldw(object + 0xEC);
    if (!attribute || ldw(attribute + 4) != 2 || !gc_ld8(gc_mem, attribute + 0x14 + kKeyFrameRuns)) return original(c);
    finish_frame(c); // The GX thread reads the last frame's vertices.
    const std::uint32_t count = ldw(attribute + 0x10);
    const std::uint32_t vertices = ldw(ldw(object + 0x0C) + 0x2C);
    if (moving_vertices.insert(vertices).second) pieces.clear();
    if (!blend_vertices(c, object, attribute)) return c->r[3] = object, original(c);
    if (checking()) {
        static unsigned same[2];
        const std::vector<std::uint8_t> mine(host(vertices), host(vertices) + count * 12);
        c->r[3] = object;
        original(c);
        return checked("blended vertices", !std::memcmp(mine.data(), host(vertices), mine.size()), same);
    }
    stw(attribute + 0x10, 0); // The rest of the function, without its loop.
    c->r[3] = object;
    original(c);
    stw(attribute + 0x10, count);
}

// HandleReverb of the SDK's reverb_hi.c, one channel of 160 samples.
namespace {
bool reverb(std::uint32_t samples, std::uint32_t work, std::uint32_t channel) {
    if (channel > 2) return false;
    // The game's build stores the predelay's advanced position at the wrong address, which leaves a delay of one sample.
    const std::uint32_t predelay = ldw(work + 0x1A4), line = ldw(work + 0x1AC + channel * 4), delay = ldw(work + 0x1B8 + channel * 4);
    float before = predelay ? ldf(delay) : 0;
    struct Line {
        std::uint32_t in, out, length;
        std::uint8_t* data;
        float last;
        void load(std::uint32_t ea) {
            in = ldw(ea) / 4, out = ldw(ea + 4) / 4, length = ldw(ea + 8) / 4, data = host(ldw(ea + 12)), last = ldf(ea + 16);
        }
        void save(std::uint32_t ea) const { stw(ea, in * 4), stw(ea + 4, out * 4), stf(ea + 16, last); }
        void step(float v) {
            const std::uint32_t w = __builtin_bswap32(gc_f2u(v));
            std::memcpy(data + in * 4, &w, 4);
            std::uint32_t r;
            std::memcpy(&r, data + out * 4, 4);
            last = gc_u2f(__builtin_bswap32(r));
            if (++in == length) in = 0;
            if (++out == length) out = 0;
        }
    } ap[3], comb[3];
    const std::uint32_t ap_at = work + channel * 60, comb_at = work + 0xB4 + channel * 60;
    float gain[3];
    for (unsigned i = 0; i < 3; ++i) {
        ap[i].load(ap_at + i * 20), comb[i].load(comb_at + i * 20), gain[i] = ldf(work + 0x16C + (channel * 3 + i) * 4);
        if (!ap[i].length || !comb[i].length || ap[i].in >= ap[i].length || ap[i].out >= ap[i].length ||
            comb[i].in >= comb[i].length || comb[i].out >= comb[i].length)
            return false;
    }
    const float pass = ldf(work + 0x168), level = ldf(work + 0x19C), damping = ldf(work + 0x1A0);
    const float wet = level * 0.6f, dry = 0.6f - wet;
    const std::uint32_t low_at = work + 0x190 + channel * 4;
    float low = ldf(low_at);
    std::uint8_t* const io = host(samples);
    for (unsigned i = 0; i < 160; ++i) {
        std::uint32_t raw;
        std::memcpy(&raw, io + i * 4, 4);
        const float x = static_cast<float>(static_cast<std::int32_t>(__builtin_bswap32(raw))), sent = predelay ? before : x;
        before = x;
        for (unsigned k = 0; k < 3; ++k) comb[k].step(std::fma(gain[k], comb[k].last, sent));
        float v = float(comb[0].last + comb[1].last) + comb[2].last;
        for (unsigned k = 0; k < 2; ++k) {
            const float d = ap[k].last, in = std::fma(pass, d, v);
            v = std::fma(-pass, in, d);
            ap[k].step(in);
        }
        low = v = std::fma(damping, low, float(v * 0.3f));
        const float d = ap[2].last, in = std::fma(pass, d, v);
        v = std::fma(-pass, in, d);
        ap[2].step(in);
        const std::uint32_t w = __builtin_bswap32(static_cast<std::uint32_t>(vcvts_s32_f32(std::fma(wet, v, float(dry * x)))));
        std::memcpy(io + i * 4, &w, 4);
    }
    for (unsigned i = 0; i < 3; ++i) ap[i].save(ap_at + i * 20), comb[i].save(comb_at + i * 20);
    stf(low_at, low);
    if (predelay) {
        stf(delay, before);
        stw(line + 0x1B8, delay + 4 == line + (predelay - 1) * 4 ? line : delay + 4);
    }
    return true;
}
} // namespace
FFCC_NATIVE wrap_FfReverb(gc_ctx* c, gc_func original) {
    const std::uint32_t samples = c->r[3], work = c->r[4], channel = c->r[5];
    if (!checking()) {
        if (!reverb(samples, work, channel)) original(c);
        return;
    }
    // What either writes: the samples, the work area and the six delay lines.
    struct Area {
        std::uint32_t at, size;
        std::vector<std::uint8_t> before, mine;
    };
    std::vector<Area> areas{{samples, 640, {}, {}}, {work, 0x1C4, {}, {}}};
    for (unsigned i = 0; i < 6 && channel < 3; ++i) {
        const std::uint32_t line = work + (i / 3) * 0xB4 + channel * 60 + i % 3 * 20;
        areas.push_back({ldw(line + 12), ldw(line + 8), {}, {}});
    }
    if (const std::uint32_t predelay = ldw(work + 0x1A4); predelay && channel < 3)
        areas.push_back({ldw(work + 0x1AC + channel * 4), std::max(predelay * 4, 0x1BCu), {}, {}});
    for (auto& a : areas) a.before.assign(host(a.at), host(a.at) + a.size);
    const bool done = reverb(samples, work, channel);
    for (auto& a : areas) a.mine.assign(host(a.at), host(a.at) + a.size), std::memcpy(host(a.at), a.before.data(), a.size);
    c->r[3] = samples, c->r[4] = work, c->r[5] = channel;
    original(c);
    bool same = true;
    for (auto& a : areas) same = same && !std::memcmp(a.mine.data(), host(a.at), a.size);
    static unsigned count[2];
    checked(done ? "reverb" : "reverb left to the game", same, count);
}
