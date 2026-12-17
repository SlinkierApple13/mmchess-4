#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <zstd.h>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;

constexpr int COLS = 9;
constexpr int ROWS = 10;
constexpr int S = COLS * ROWS; // 90
constexpr int HALF_COLS = 5;   // a..e (0..4)
constexpr int HALF_ROWS = 5;   // 0..4
constexpr int PAWN_N = 72;     // White P: sq 18..89 (ranks 2..9), Black P: sq 0..71 (ranks 0..7)
constexpr int WP_MIN = 18;
constexpr int PAIR90_N = S * (S - 1) / 2;         // 4005
constexpr int PAIR72_N = PAWN_N * (PAWN_N - 1) / 2; // 2556
constexpr int TRIPLE90_N = S * (S - 1) * (S - 2) / 6; // 117480

constexpr int WHITE = 0;
constexpr int BLACK = 1;

constexpr size_t CHUNK_SZ = 65536;
constexpr int W5_BLOCK_SHIFT = 18;
constexpr size_t W5_BLOCK_SIZE = size_t(1) << W5_BLOCK_SHIFT; // 262,144 states/block

// 1-byte/state bit layout during retrograde WDL5 solve
constexpr uint8_t ST_MASK    = 0x07;
constexpr uint8_t ST_UNK     = 0;
constexpr uint8_t ST_LOSS    = 1;
constexpr uint8_t ST_BLOSS   = 2;
constexpr uint8_t ST_CWIN    = 3;
constexpr uint8_t ST_WIN     = 4;
constexpr uint8_t ST_INV     = 5;

constexpr uint8_t F_NO_LOSS  = 0x08;
constexpr uint8_t F_DTZ150   = 0x10;
constexpr uint8_t F_FRONTIER = 0x20;
constexpr uint8_t F_CAND     = 0x40;
constexpr uint8_t F_NEXT     = 0x80;

constexpr uint8_t CF_FRONT   = 1u << 0;
constexpr uint8_t CF_CAND    = 1u << 1;
constexpr uint8_t CF_NEXT    = 1u << 2;

// 4-piece WDL5 values (matches WDL5 standard)
constexpr uint8_t W4_LOSS  = 0;
constexpr uint8_t W4_BLOSS = 1;
constexpr uint8_t W4_DRAW  = 2;
constexpr uint8_t W4_CWIN  = 3;
constexpr uint8_t W4_WIN   = 4;
constexpr uint8_t W4_INV   = 255;

constexpr uint8_t WDL_INV  = 255;

enum PieceType : uint8_t {
    PT_K = 0, PT_Q = 1, PT_S = 2, PT_R = 3, PT_M = 4, PT_B = 5, PT_N = 6, PT_C = 7, PT_P = 8, PT_NONE = 255
};

constexpr PieceType PAWNLESS_TYPES[7] = {PT_Q, PT_S, PT_R, PT_M, PT_B, PT_N, PT_C};
constexpr PieceType ALL8_TYPES[8]     = {PT_Q, PT_S, PT_R, PT_M, PT_B, PT_N, PT_C, PT_P};
constexpr PieceType TERR_PROM_TYPES[3]  = {PT_B, PT_N, PT_C};
constexpr PieceType FINAL_PROM_TYPES[6] = {PT_R, PT_S, PT_M, PT_B, PT_N, PT_C};

char pt_char(PieceType pt) {
    switch (pt) {
        case PT_K: return 'K'; case PT_Q: return 'Q'; case PT_S: return 'S';
        case PT_R: return 'R'; case PT_M: return 'M'; case PT_B: return 'B';
        case PT_N: return 'N'; case PT_C: return 'C'; case PT_P: return 'P';
        default: return '?';
    }
}

PieceType char_to_pt(char c) {
    switch (c) {
        case 'K': case 'k': return PT_K; case 'Q': case 'q': return PT_Q; case 'S': case 's': return PT_S;
        case 'R': case 'r': return PT_R; case 'M': case 'm': return PT_M; case 'B': case 'b': return PT_B;
        case 'N': case 'n': return PT_N; case 'C': case 'c': return PT_C; case 'P': case 'p': return PT_P;
        default: return PT_NONE;
    }
}

struct NeighborList {
    uint8_t n = 0;
    uint8_t sq[12]{};
};

NeighborList K_NEI[S], N_NEI[S], M_NEI[S];
bool K_ADJ[S][S], N_ATK[S][S], M_ATK[S][S];
uint8_t FLIP_X[S], FLIP_Y[S];
uint8_t QUAD_SQ[25]; int8_t QUAD_ID[S];
uint8_t HALF_SQ[50]; int8_t HALF_ID[S];

int PAIR90_IDX[S][S];
uint8_t PAIR90_A[PAIR90_N], PAIR90_B[PAIR90_N];

int PAIR72_IDX[PAWN_N][PAWN_N];
uint8_t PAIR72_A[PAIR72_N], PAIR72_B[PAIR72_N];

uint8_t TRIPLE90_A[TRIPLE90_N], TRIPLE90_B[TRIPLE90_N], TRIPLE90_C[TRIPLE90_N];

inline int triple90_idx(int a, int b, int c) {
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
    return (c * (c - 1) * (c - 2)) / 6 + (b * (b - 1)) / 2 + a;
}

constexpr int ORTHO[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
constexpr int DIAG[4][2]  = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
constexpr int ALL8[8][2]  = {{1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1}};
constexpr int KNIGHT_D[8][2] = {{1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2}};

void init_tables() {
    std::memset(K_ADJ, 0, sizeof(K_ADJ));
    std::memset(N_ATK, 0, sizeof(N_ATK));
    std::memset(M_ATK, 0, sizeof(M_ATK));
    std::memset(QUAD_ID, -1, sizeof(QUAD_ID));
    std::memset(HALF_ID, -1, sizeof(HALF_ID));
    std::memset(PAIR90_IDX, -1, sizeof(PAIR90_IDX));
    std::memset(PAIR72_IDX, -1, sizeof(PAIR72_IDX));

    int qcnt = 0, hcnt = 0;
    for (int s = 0; s < S; ++s) {
        int x = s % COLS, y = s / COLS;
        FLIP_X[s] = static_cast<uint8_t>(y * COLS + (COLS - 1 - x));
        FLIP_Y[s] = static_cast<uint8_t>((ROWS - 1 - y) * COLS + x);
        if (x < HALF_COLS && y < HALF_ROWS) { QUAD_SQ[qcnt] = static_cast<uint8_t>(s); QUAD_ID[s] = static_cast<int8_t>(qcnt++); }
        if (x < HALF_COLS) { HALF_SQ[hcnt] = static_cast<uint8_t>(s); HALF_ID[s] = static_cast<int8_t>(hcnt++); }
        for (auto& d : ALL8) {
            int nx = x + d[0], ny = y + d[1];
            if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS) {
                int t = ny * COLS + nx;
                K_NEI[s].sq[K_NEI[s].n++] = static_cast<uint8_t>(t);
                K_ADJ[s][t] = true;
            }
        }
        for (auto& d : KNIGHT_D) {
            int nx = x + d[0], ny = y + d[1];
            if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS) {
                int t = ny * COLS + nx;
                N_NEI[s].sq[N_NEI[s].n++] = static_cast<uint8_t>(t);
                N_ATK[s][t] = true;
                M_NEI[s].sq[M_NEI[s].n++] = static_cast<uint8_t>(t);
                M_ATK[s][t] = true;
            }
        }
        for (auto& d : ORTHO) {
            int nx = x + d[0], ny = y + d[1];
            if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS) {
                int t = ny * COLS + nx;
                M_NEI[s].sq[M_NEI[s].n++] = static_cast<uint8_t>(t);
                M_ATK[s][t] = true;
            }
        }
    }
    int p90 = 0;
    for (int a = 0; a < S; ++a)
        for (int b = a + 1; b < S; ++b) {
            PAIR90_IDX[a][b] = PAIR90_IDX[b][a] = p90;
            PAIR90_A[p90] = static_cast<uint8_t>(a);
            PAIR90_B[p90] = static_cast<uint8_t>(b);
            ++p90;
        }
    int p72 = 0;
    for (int a = 0; a < PAWN_N; ++a)
        for (int b = a + 1; b < PAWN_N; ++b) {
            PAIR72_IDX[a][b] = PAIR72_IDX[b][a] = p72;
            PAIR72_A[p72] = static_cast<uint8_t>(a);
            PAIR72_B[p72] = static_cast<uint8_t>(b);
            ++p72;
        }
    for (int c = 2; c < S; ++c)
        for (int b = 1; b < c; ++b)
            for (int a = 0; a < b; ++a) {
                int id = triple90_idx(a, b, c);
                TRIPLE90_A[id] = static_cast<uint8_t>(a);
                TRIPLE90_B[id] = static_cast<uint8_t>(b);
                TRIPLE90_C[id] = static_cast<uint8_t>(c);
            }
}

inline bool on_rank0(int sq) { return sq < COLS; }
inline bool on_rank9(int sq) { return sq >= S - COLS; }
inline bool in_enemy_terr(int sq, int side) {
    int r = sq / COLS;
    return (side == WHITE) ? (r >= 7) : (r <= 2);
}
inline bool on_enemy_back(int sq, int side) {
    return (side == WHITE) ? on_rank9(sq) : on_rank0(sq);
}

// =========================================================================
// Exact 5-piece Geometry, Attacks, Quiet Moves, and Captures (occ1..occ4)
// =========================================================================
inline bool ray_clear_diag(int px, int py, int tx, int ty, int o1, int o2, int o3, int o4 = -1) {
    int dx = tx - px, dy = ty - py;
    if (dx == 0 || std::abs(dx) != std::abs(dy)) return false;
    int sx = (dx > 0) ? 1 : -1, sy = (dy > 0) ? 1 : -1;
    int x = px + sx, y = py + sy;
    while (x != tx) {
        int u = y * COLS + x;
        if (u == o1 || u == o2 || u == o3 || u == o4) return false;
        x += sx; y += sy;
    }
    return true;
}

inline bool ray_clear_ortho(int px, int py, int tx, int ty, int o1, int o2, int o3, int o4 = -1) {
    if ((px != tx && py != ty) || (px == tx && py == ty)) return false;
    int sx = (tx > px) ? 1 : (tx < px ? -1 : 0);
    int sy = (ty > py) ? 1 : (ty < py ? -1 : 0);
    int x = px + sx, y = py + sy;
    while (x != tx || y != ty) {
        int u = y * COLS + x;
        if (u == o1 || u == o2 || u == o3 || u == o4) return false;
        x += sx; y += sy;
    }
    return true;
}

inline bool piece_attacks(PieceType pt, int p, int target, bool powered, int o1, int o2, int o3 = -1, int o4 = -1) {
    if (pt == PT_N) return N_ATK[p][target];
    if (pt == PT_M) return M_ATK[p][target];
    if (pt == PT_K) {
        if (K_ADJ[p][target]) return true;
        if (!powered) return false;
        return ray_clear_ortho(p % COLS, p / COLS, target % COLS, target / COLS, o1, o2, o3, o4);
    }
    if (pt == PT_Q) {
        if (K_ADJ[p][target]) return true;
        if (!powered) return false;
        return ray_clear_diag(p % COLS, p / COLS, target % COLS, target / COLS, o1, o2, o3, o4);
    }
    int px = p % COLS, py = p / COLS, tx = target % COLS, ty = target / COLS;
    if (pt == PT_B) return ray_clear_diag(px, py, tx, ty, o1, o2, o3, o4);
    if (pt == PT_R) return ray_clear_ortho(px, py, tx, ty, o1, o2, o3, o4);
    if (pt == PT_S) {
        int dx = tx - px, dy = ty - py, ax = std::abs(dx), ay = std::abs(dy);
        if (ax <= 1 && ay <= 1 && (ax + ay > 0)) return true;
        if ((ax == 2 && ay == 0) || (ax == 0 && ay == 2) || (ax == 2 && ay == 2)) {
            int mid = (py + dy / 2) * COLS + (px + dx / 2);
            return mid != o1 && mid != o2 && mid != o3 && mid != o4;
        }
        return false;
    }
    if (pt == PT_C) {
        if ((px != tx && py != ty) || p == target) return false;
        int sx = (tx > px) ? 1 : (tx < px ? -1 : 0);
        int sy = (ty > py) ? 1 : (ty < py ? -1 : 0);
        int screens = 0, x = px + sx, y = py + sy;
        while (x != tx || y != ty) {
            int u = y * COLS + x;
            if (u == o1 || u == o2 || u == o3 || u == o4) { if (++screens > 1) return false; }
            x += sx; y += sy;
        }
        return screens == 1;
    }
    return false;
}

inline bool piece_attacks_side(PieceType pt, int side, int p, int target, bool powered, int o1, int o2, int o3 = -1, int o4 = -1) {
    if (pt == PT_P) {
        int px = p % COLS, py = p / COLS;
        int ny = py + (side == WHITE ? 1 : -1);
        int tx = target % COLS, ty = target / COLS;
        return ty == ny && std::abs(tx - px) == 1;
    }
    return piece_attacks(pt, p, target, powered, o1, o2, o3, o4);
}

template <typename AttackMidFn>
inline void gen_pawn_pushes_5(int p, int side, int o1, int o2, int o3, int o4, AttackMidFn&& mid_attacked, uint8_t* out, int& cnt) {
    cnt = 0;
    auto blocked = [&](int u) { return u == o1 || u == o2 || u == o3 || u == o4; };
    int step = (side == WHITE) ? COLS : -COLS;
    int r = p / COLS;
    if ((side == WHITE && r < ROWS - 1) || (side == BLACK && r > 0)) {
        int f1 = p + step;
        if (!blocked(f1)) {
            out[cnt++] = static_cast<uint8_t>(f1);
            if (!in_enemy_terr(f1, side)) {
                int f2 = f1 + step;
                if (f2 >= 0 && f2 < S && !blocked(f2) && !mid_attacked(f1)) {
                    out[cnt++] = static_cast<uint8_t>(f2);
                }
            }
        }
    }
}

inline void gen_ray_quiet(const int dirs[4][2], int p, int o1, int o2, int o3, int o4, uint8_t* out, int& cnt) {
    int px = p % COLS, py = p / COLS;
    for (int d = 0; d < 4; ++d) {
        int sx = dirs[d][0], sy = dirs[d][1];
        int x = px + sx, y = py + sy;
        while (x >= 0 && x < COLS && y >= 0 && y < ROWS) {
            int u = y * COLS + x;
            if (u == o1 || u == o2 || u == o3 || u == o4) break;
            out[cnt++] = static_cast<uint8_t>(u);
            x += sx; y += sy;
        }
    }
}

inline void gen_quiet_nonpawn(PieceType pt, int p, bool powered, int o1, int o2, int o3, int o4, uint8_t* out, int& cnt) {
    cnt = 0;
    auto blocked = [&](int u) { return u == o1 || u == o2 || u == o3 || u == o4; };
    if (pt == PT_N) {
        for (int k = 0; k < N_NEI[p].n; ++k) if (!blocked(N_NEI[p].sq[k])) out[cnt++] = N_NEI[p].sq[k];
    } else if (pt == PT_M) {
        for (int k = 0; k < M_NEI[p].n; ++k) if (!blocked(M_NEI[p].sq[k])) out[cnt++] = M_NEI[p].sq[k];
    } else if (pt == PT_B) {
        gen_ray_quiet(DIAG, p, o1, o2, o3, o4, out, cnt);
    } else if (pt == PT_R || pt == PT_C) {
        gen_ray_quiet(ORTHO, p, o1, o2, o3, o4, out, cnt);
    } else if (pt == PT_S) {
        int px = p % COLS, py = p / COLS;
        for (auto& d : ALL8) {
            int x1 = px + d[0], y1 = py + d[1];
            if (x1 < 0 || x1 >= COLS || y1 < 0 || y1 >= ROWS) continue;
            int s1 = y1 * COLS + x1;
            if (!blocked(s1)) {
                out[cnt++] = static_cast<uint8_t>(s1);
                int x2 = x1 + d[0], y2 = y1 + d[1];
                if (x2 >= 0 && x2 < COLS && y2 >= 0 && y2 < ROWS) {
                    int s2 = y2 * COLS + x2;
                    if (!blocked(s2)) out[cnt++] = static_cast<uint8_t>(s2);
                }
            }
        }
    } else if (pt == PT_K) {
        if (!powered) {
            for (int k = 0; k < K_NEI[p].n; ++k) if (!blocked(K_NEI[p].sq[k])) out[cnt++] = K_NEI[p].sq[k];
        } else {
            int px = p % COLS, py = p / COLS;
            for (auto& d : DIAG) {
                int nx = px + d[0], ny = py + d[1];
                if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS && !blocked(ny * COLS + nx))
                    out[cnt++] = static_cast<uint8_t>(ny * COLS + nx);
            }
            gen_ray_quiet(ORTHO, p, o1, o2, o3, o4, out, cnt);
        }
    } else if (pt == PT_Q) {
        if (!powered) {
            for (int k = 0; k < K_NEI[p].n; ++k) if (!blocked(K_NEI[p].sq[k])) out[cnt++] = K_NEI[p].sq[k];
        } else {
            int px = p % COLS, py = p / COLS;
            for (auto& d : ORTHO) {
                int nx = px + d[0], ny = py + d[1];
                if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS && !blocked(ny * COLS + nx))
                    out[cnt++] = static_cast<uint8_t>(ny * COLS + nx);
            }
            gen_ray_quiet(DIAG, p, o1, o2, o3, o4, out, cnt);
        }
    }
}

inline bool piece_capture_dest(PieceType pt, int p, int target, bool powered, int o1, int o2, int o3, uint8_t& land_sq) {
    if (pt == PT_S) {
        int px = p % COLS, py = p / COLS, tx = target % COLS, ty = target / COLS;
        int dx = tx - px, dy = ty - py, ax = std::abs(dx), ay = std::abs(dy);
        if (ax <= 1 && ay <= 1 && (ax + ay > 0)) { land_sq = static_cast<uint8_t>(target); return true; }
        if ((ax == 2 && ay == 0) || (ax == 0 && ay == 2) || (ax == 2 && ay == 2)) {
            int mid = (py + dy / 2) * COLS + (px + dx / 2);
            if (mid != o1 && mid != o2 && mid != o3) { land_sq = static_cast<uint8_t>(mid); return true; }
        }
        return false;
    }
    if (piece_attacks(pt, p, target, powered, o1, o2, o3)) {
        land_sq = static_cast<uint8_t>(target);
        return true;
    }
    return false;
}

// =========================================================================
// Compact 4-piece WDL5 Dependency Loader (.mmtb + optional .mmdtz)
// =========================================================================
enum MmtbFlags : uint32_t {
    FLAG_IS_3V1 = 1u << 0, FLAG_HAS_Y_SYM = 1u << 1, FLAG_SAME_PAIR = 1u << 2,
    FLAG_IS_3PC = 1u << 3, FLAG_HALF_TURN = 1u << 4,
};

#pragma pack(push, 1)
struct MmtbHeader {
    char magic[8];
    uint32_t version, flags;
    uint8_t p1, p2, wk_count, bytes_per_state, block_shift, p1_sq_count, p2_sq_count, reserved0;
    uint64_t num_states;
    uint32_t num_blocks, zstd_level;
    uint64_t checksum, total_comp_bytes, reserved1;
};
#pragma pack(pop)

struct DepTable4 {
    MmtbHeader hdr{};
    std::vector<uint8_t> wdl5; // W4_LOSS(0), W4_BLOSS(1), W4_DRAW(2), W4_CWIN(3), W4_WIN(4)
    uint64_t half_states = 0;

    void load(const fs::path& dir, bool is_3v1, PieceType a, PieceType b) {
        std::string stem = is_3v1 ? (std::string("K") + pt_char(a) + pt_char(b) + "_K")
                                  : (std::string("K") + pt_char(a) + "_K" + pt_char(b));
        fs::path tb_path = dir / (stem + ".mmtb");
        fs::path dtz_path = dir / (stem + ".mmdtz");

        std::FILE* f = std::fopen(tb_path.string().c_str(), "rb");
        if (!f) { std::fprintf(stderr, "Missing 4pc dep %s\n", tb_path.string().c_str()); std::abort(); }
        if (std::fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) std::abort();
        if (std::memcmp(hdr.magic, "MMTB414\0", 8) != 0 || hdr.version != 2) std::abort();
        std::vector<uint64_t> offsets(hdr.num_blocks + 1);
        if (std::fread(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size()) std::abort();
        std::vector<uint8_t> payload(hdr.total_comp_bytes);
        if (!payload.empty() && std::fread(payload.data(), 1, payload.size(), f) != payload.size()) std::abort();
        std::fclose(f);

        std::vector<uint8_t> raw(hdr.num_states * hdr.bytes_per_state);
        for (uint32_t bl = 0; bl < hdr.num_blocks; ++bl) {
            uint64_t s0 = uint64_t(bl) << hdr.block_shift;
            uint64_t cnt = std::min<uint64_t>(uint64_t(1) << hdr.block_shift, hdr.num_states - s0);
            size_t out_b = cnt * hdr.bytes_per_state;
            size_t dsz = ZSTD_decompress(&raw[s0 * hdr.bytes_per_state], out_b, &payload[offsets[bl]], offsets[bl + 1] - offsets[bl]);
            if (ZSTD_isError(dsz) || dsz != out_b) std::abort();
        }
        payload.clear(); payload.shrink_to_fit();

        // Only KS_KM has DTZ > 150 among all 71 4-piece endgames; still check .mmdtz cleanly if it exists!
        std::vector<uint16_t> dtz_vals;
        bool has_dtz = fs::exists(dtz_path);
        if (has_dtz) {
            MmtbHeader dh{};
            std::FILE* df = std::fopen(dtz_path.string().c_str(), "rb");
            if (!df) std::abort();
            if (std::fread(&dh, 1, sizeof(dh), df) != sizeof(dh)) std::abort();
            if (std::memcmp(dh.magic, "MMDZ414\0", 8) != 0 || dh.version != 2) std::abort();
            std::vector<uint64_t> doff(dh.num_blocks + 1);
            if (std::fread(doff.data(), sizeof(uint64_t), doff.size(), df) != doff.size()) std::abort();
            std::vector<uint8_t> dpay(dh.total_comp_bytes);
            if (!dpay.empty() && std::fread(dpay.data(), 1, dpay.size(), df) != dpay.size()) std::abort();
            std::fclose(df);

            std::vector<uint8_t> draw(dh.num_states * dh.bytes_per_state);
            for (uint32_t bl = 0; bl < dh.num_blocks; ++bl) {
                uint64_t s0 = uint64_t(bl) << dh.block_shift;
                uint64_t cnt = std::min<uint64_t>(uint64_t(1) << dh.block_shift, dh.num_states - s0);
                size_t out_b = cnt * dh.bytes_per_state;
                size_t dsz = ZSTD_decompress(&draw[s0 * dh.bytes_per_state], out_b, &dpay[doff[bl]], doff[bl + 1] - doff[bl]);
                if (ZSTD_isError(dsz) || dsz != out_b) std::abort();
            }
            dtz_vals.resize(dh.num_states);
            if (dh.bytes_per_state == 1) {
                for (uint64_t i = 0; i < dh.num_states; ++i) dtz_vals[i] = draw[i];
            } else {
                for (uint64_t i = 0; i < dh.num_states; ++i) std::memcpy(&dtz_vals[i], &draw[i * 2], 2);
            }
        }

        half_states = (hdr.flags & FLAG_HALF_TURN) ? hdr.num_states : (hdr.num_states >> 1);
        wdl5.resize(hdr.num_states);
        for (uint64_t i = 0; i < hdr.num_states; ++i) {
            int8_t v = 0;
            if (hdr.bytes_per_state == 1) v = static_cast<int8_t>(raw[i]);
            else {
                int16_t v2 = 0; std::memcpy(&v2, &raw[i * 2], 2);
                v = (v2 == 0) ? 0 : (v2 > 0 ? 1 : -1);
            }
            if (v == 0) wdl5[i] = W4_DRAW;
            else {
                bool gt150 = has_dtz && (dtz_vals[i] > 150);
                if (v > 0) wdl5[i] = gt150 ? W4_CWIN : W4_WIN;
                else wdl5[i] = gt150 ? W4_BLOSS : W4_LOSS;
            }
        }
    }

    inline uint8_t lookup_2v2(int wk, int wa, int bk, int bb, int turn) const {
        if ((hdr.flags & FLAG_HALF_TURN) && turn == 1) {
            int nwk = FLIP_Y[bk], nwa = FLIP_Y[bb], nbk = FLIP_Y[wk], nbb = FLIP_Y[wa];
            wk = nwk; wa = nwa; bk = nbk; bb = nbb;
            turn = 0;
        }
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; wa = FLIP_X[wa]; bk = FLIP_X[bk]; bb = FLIP_X[bb]; }
        if ((hdr.flags & FLAG_HAS_Y_SYM) && (wk / COLS) >= HALF_ROWS) {
            wk = FLIP_Y[wk]; wa = FLIP_Y[wa]; bk = FLIP_Y[bk]; bb = FLIP_Y[bb];
        }
        int wk_id = (hdr.flags & FLAG_HAS_Y_SYM) ? QUAD_ID[wk] : HALF_ID[wk];
        int p1_id = (hdr.p1 == PT_P) ? (wa - WP_MIN) : wa;
        int p2_id = bb;
        uint64_t local = (((uint64_t(wk_id) * hdr.p1_sq_count + p1_id) * hdr.p2_sq_count + p2_id) * S) + bk;
        return wdl5[uint64_t(turn) * half_states + local];
    }

    inline uint8_t lookup_3v1(int wk, int p1, int p2, int bk, int turn) const {
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; bk = FLIP_X[bk]; }
        if ((hdr.flags & FLAG_HAS_Y_SYM) && (wk / COLS) >= HALF_ROWS) {
            wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; bk = FLIP_Y[bk];
        }
        int wk_id = (hdr.flags & FLAG_HAS_Y_SYM) ? QUAD_ID[wk] : HALF_ID[wk];
        uint64_t pc = 0, pcnt = 0;
        if (hdr.flags & FLAG_SAME_PAIR) {
            if (hdr.p1 == PT_P) {
                pcnt = PAIR72_N;
                pc = PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN];
            } else {
                pcnt = PAIR90_N;
                pc = PAIR90_IDX[p1][p2];
            }
        } else {
            pcnt = uint64_t(hdr.p1_sq_count) * hdr.p2_sq_count;
            int i1 = (hdr.p1 == PT_P) ? (p1 - WP_MIN) : p1;
            int i2 = (hdr.p2 == PT_P) ? (p2 - WP_MIN) : p2;
            pc = uint64_t(i1) * hdr.p2_sq_count + i2;
        }
        uint64_t local = (uint64_t(wk_id) * pcnt + pc) * S + bk;
        return wdl5[uint64_t(turn) * half_states + local];
    }
};

// =========================================================================
// .mmw5 (1C 256K WDL5) Binary Format + Streaming Lossless Compressor & Prober
// =========================================================================
enum Mmw5Flags : uint32_t {
    W5_IS_4V1    = 1u << 0,
    W5_HAS_Y_SYM = 1u << 1,
    W5_SAME_AB   = 1u << 2,
    W5_SAME_BC   = 1u << 3,
    W5_ALL_ABC   = 1u << 4,
};

#pragma pack(push, 1)
struct Mmw5Header {
    char magic[8];           // "MMW5414\0"
    uint32_t version;        // 1
    uint32_t flags;
    uint8_t pt_a, pt_b, pt_c, num_classes; // 3 or 5
    uint8_t wk_count, block_shift, n_axes, reserved0;
    uint8_t axis_perm[6];    // spatial permutation of [1..n_axes-1] (0 = turn outer)
    uint16_t reserved1;
    uint64_t num_states;
    uint64_t legal_states;
    uint32_t num_blocks;
    uint32_t zstd_level;
    uint64_t total_comp_bytes;
};
#pragma pack(pop)
static_assert(sizeof(Mmw5Header) == 64, "Mmw5Header must be 64 bytes");

enum W5BlockMode : uint8_t {
    W5MODE_CONST = 0, W5MODE_SPARSE = 1, W5MODE_RLE = 2, W5MODE_BASE35 = 3, W5MODE_RAW = 4
};

inline size_t zstd_compress_fast(const uint8_t* in, size_t n, int level, std::vector<uint8_t>& out) {
    thread_local struct CCtxWrap {
        ZSTD_CCtx* ctx = ZSTD_createCCtx();
        ~CCtxWrap() { if (ctx) ZSTD_freeCCtx(ctx); }
    } cw;
    ZSTD_CCtx_reset(cw.ctx, ZSTD_reset_session_only);
    ZSTD_CCtx_setParameter(cw.ctx, ZSTD_c_compressionLevel, level);
    int wlog = 10;
    while (wlog < 18 && (size_t(1) << wlog) < n) ++wlog;
    ZSTD_CCtx_setParameter(cw.ctx, ZSTD_c_windowLog, wlog);
    out.resize(ZSTD_compressBound(n));
    size_t csz = ZSTD_compress2(cw.ctx, out.data(), out.size(), in, n);
    if (ZSTD_isError(csz)) { std::fprintf(stderr, "ZSTD err: %s\n", ZSTD_getErrorName(csz)); std::abort(); }
    out.resize(csz);
    return csz;
}

inline void put_uvarint(std::vector<uint8_t>& out, uint32_t v) {
    while (v >= 0x80u) { out.push_back(static_cast<uint8_t>((v & 0x7Fu) | 0x80u)); v >>= 7; }
    out.push_back(static_cast<uint8_t>(v));
}

inline uint32_t get_uvarint(const uint8_t*& p, const uint8_t* end) {
    uint32_t v = 0; int sh = 0;
    while (p < end) {
        uint8_t b = *p++;
        v |= uint32_t(b & 0x7Fu) << sh;
        if (!(b & 0x80u)) return v;
        sh += 7;
    }
    std::abort();
}

inline void bridge_fill(const uint8_t* src, size_t n, uint8_t def_val, std::vector<uint8_t>& dst) {
    dst.resize(n);
    size_t i = 0;
    uint8_t left = def_val;
    while (i < n) {
        if (src[i] != WDL_INV) {
            dst[i] = src[i]; left = src[i]; ++i;
        } else {
            size_t j = i;
            while (j < n && src[j] == WDL_INV) ++j;
            uint8_t fill = (i == 0 && j < n) ? src[j] : left;
            std::memset(&dst[i], fill, j - i);
            i = j;
        }
    }
}

inline void pack_base35(const uint8_t* vals, size_t n, int K, std::vector<uint8_t>& out) {
    out.clear();
    if (K == 3) {
        out.reserve((n + 4) / 5);
        for (size_t i = 0; i < n; i += 5) {
            uint8_t v = 0, w = 1;
            for (int j = 0; j < 5 && i + j < n; ++j) { v += vals[i + j] * w; w *= 3; }
            out.push_back(v);
        }
    } else {
        out.reserve((n + 2) / 3);
        for (size_t i = 0; i < n; i += 3) {
            uint8_t v = 0, w = 1;
            for (int j = 0; j < 3 && i + j < n; ++j) { v += vals[i + j] * w; w *= 5; }
            out.push_back(v);
        }
    }
}

inline void unpack_base35(const uint8_t* in, size_t n, int K, std::vector<uint8_t>& out) {
    out.resize(n);
    if (K == 3) {
        size_t p = 0;
        for (size_t i = 0; i < n; i += 5) {
            uint8_t v = in[p++];
            for (int j = 0; j < 5 && i + j < n; ++j) { out[i + j] = v % 3; v /= 3; }
        }
    } else {
        size_t p = 0;
        for (size_t i = 0; i < n; i += 3) {
            uint8_t v = in[p++];
            for (int j = 0; j < 3 && i + j < n; ++j) { out[i + j] = v % 5; v /= 5; }
        }
    }
}

std::vector<uint8_t> decode_w5_block(const uint8_t* comp, size_t comp_sz, size_t cnt, int K) {
    std::vector<uint8_t> out;
    uint8_t mode = comp[0];
    if (mode == W5MODE_CONST) {
        out.assign(cnt, comp[1]);
        return out;
    }
    if (mode == W5MODE_SPARSE) {
        uint8_t maj = comp[1];
        out.assign(cnt, maj);
        if (comp_sz > 2) {
            unsigned long long dsz = ZSTD_getFrameContentSize(comp + 2, comp_sz - 2);
            std::vector<uint8_t> dec(static_cast<size_t>(dsz));
            if (ZSTD_decompress(dec.data(), dec.size(), comp + 2, comp_sz - 2) != dec.size()) std::abort();
            const uint8_t* p = dec.data();
            const uint8_t* pend = p + dec.size();
            uint32_t pos = 0;
            while (p < pend) {
                uint32_t tok = get_uvarint(p, pend);
                uint32_t gap = (K == 3) ? (tok >> 1) : (tok >> 2);
                uint32_t alt = (K == 3) ? (tok & 1u) : (tok & 3u);
                pos += gap;
                out[pos] = static_cast<uint8_t>(alt >= uint32_t(maj) ? alt + 1 : alt);
            }
        }
        return out;
    }
    if (mode == W5MODE_RLE) {
        unsigned long long dsz = ZSTD_getFrameContentSize(comp + 1, comp_sz - 1);
        std::vector<uint8_t> dec(static_cast<size_t>(dsz));
        if (ZSTD_decompress(dec.data(), dec.size(), comp + 1, comp_sz - 1) != dec.size()) std::abort();
        out.reserve(cnt);
        const uint8_t* p = dec.data();
        const uint8_t* pend = p + dec.size();
        while (p < pend) {
            uint8_t v = *p++;
            uint32_t run = get_uvarint(p, pend) + 1;
            out.insert(out.end(), run, v);
        }
        if (out.size() != cnt) std::abort();
        return out;
    }
    if (mode == W5MODE_BASE35) {
        size_t p_sz = (K == 3) ? ((cnt + 4) / 5) : ((cnt + 2) / 3);
        std::vector<uint8_t> dec(p_sz);
        if (ZSTD_decompress(dec.data(), dec.size(), comp + 1, comp_sz - 1) != dec.size()) std::abort();
        unpack_base35(dec.data(), cnt, K, out);
        return out;
    }
    if (mode == W5MODE_RAW) {
        out.resize(cnt);
        if (ZSTD_decompress(out.data(), cnt, comp + 1, comp_sz - 1) != cnt) std::abort();
        return out;
    }
    std::abort();
}

// =========================================================================
// Single-turn Nibble-Packed 5-piece WDL5 Dependency Loader (.mmw5)
// =========================================================================
struct DepTable5 {
    Mmw5Header h{};
    int dims[6]{};
    bool has_y = false, same_ab = false, loaded = false;
    PieceType pt_a = PT_NONE, pt_b = PT_NONE, pt_c = PT_NONE;
    uint64_t half_n = 0;
    int need_turn = 0;
    std::vector<uint8_t> wdl_nib; // 4 bits per state: W4_LOSS..W4_WIN

    void load(const fs::path& dir, PieceType a, PieceType b, PieceType c, int turn_needed, int threads_n) {
        if (a > b) std::swap(a, b);
        std::string stem = std::string("K") + pt_char(a) + pt_char(b) + "_K" + pt_char(c);
        fs::path p = dir / (stem + ".mmw5");
        std::FILE* f = std::fopen(p.string().c_str(), "rb");
        if (!f) { std::fprintf(stderr, "Missing 5pc dep %s\n", p.string().c_str()); std::abort(); }
        if (std::fread(&h, 1, sizeof(h), f) != sizeof(h)) std::abort();
        if (std::memcmp(h.magic, "MMW5414\0", 8) != 0 || h.version != 1 || (h.flags & W5_IS_4V1)) std::abort();

        std::vector<uint64_t> offsets(h.num_blocks + 1);
        if (std::fread(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size()) std::abort();
        uint64_t pay0 = sizeof(Mmw5Header) + offsets.size() * sizeof(uint64_t);

        has_y = (h.flags & W5_HAS_Y_SYM) != 0;
        same_ab = (h.flags & W5_SAME_AB) != 0;
        pt_a = static_cast<PieceType>(h.pt_a);
        pt_b = static_cast<PieceType>(h.pt_b);
        pt_c = static_cast<PieceType>(h.pt_c);
        need_turn = turn_needed;

        dims[0] = 2; dims[1] = h.wk_count;
        if (same_ab) {
            dims[2] = (pt_a == PT_P) ? PAIR72_N : PAIR90_N;
            dims[3] = (pt_c == PT_P) ? PAWN_N : S;
            dims[4] = S;
        } else {
            dims[2] = (pt_a == PT_P) ? PAWN_N : S;
            dims[3] = (pt_b == PT_P) ? PAWN_N : S;
            dims[4] = (pt_c == PT_P) ? PAWN_N : S;
            dims[5] = S;
        }

        half_n = h.num_states / 2;
        if ((half_n & 1ULL) != 0) std::abort();
        uint64_t lo = uint64_t(turn_needed) * half_n;
        uint64_t hi = lo + half_n;
        uint32_t bl_first = static_cast<uint32_t>(lo >> h.block_shift);
        uint32_t bl_last = static_cast<uint32_t>((hi - 1) >> h.block_shift);

        uint64_t sub_off0 = offsets[bl_first];
        uint64_t sub_len = offsets[bl_last + 1] - sub_off0;
        std::vector<uint8_t> sub_pay(sub_len);
        if (sub_len > 0) {
            std::fseek(f, static_cast<long long>(pay0 + sub_off0), SEEK_SET);
            if (std::fread(sub_pay.data(), 1, sub_len, f) != sub_len) std::abort();
        }
        std::fclose(f);

        wdl_nib.assign((half_n + 1) / 2, 0);
        static const uint8_t k3_map[3] = {W4_LOSS, W4_DRAW, W4_WIN};
        static const uint8_t k5_map[5] = {W4_LOSS, W4_BLOSS, W4_DRAW, W4_CWIN, W4_WIN};
        const uint8_t* cmap = (h.num_classes == 3) ? k3_map : k5_map;

        std::atomic<uint32_t> next_bl{bl_first};
        int nt = std::max(1, std::min<int>(threads_n, static_cast<int>(bl_last - bl_first + 1)));
        std::vector<std::thread> ths;
        for (int t = 0; t < nt; ++t) {
            ths.emplace_back([&]() {
                while (true) {
                    uint32_t bl = next_bl.fetch_add(1);
                    if (bl > bl_last) break;
                    uint64_t s0 = uint64_t(bl) << h.block_shift;
                    uint64_t cnt = std::min<uint64_t>(uint64_t(1) << h.block_shift, h.num_states - s0);
                    uint64_t c_rel = offsets[bl] - sub_off0;
                    uint64_t c_sz = offsets[bl + 1] - offsets[bl];
                    auto dec = decode_w5_block(sub_pay.data() + c_rel, c_sz, cnt, h.num_classes);
                    uint64_t i_start = (s0 < lo) ? (lo - s0) : 0;
                    uint64_t i_end = (s0 + cnt > hi) ? (hi - s0) : cnt;
                    uint64_t base_loc = (s0 + i_start) - lo;
                    uint64_t nloc = i_end - i_start;
                    // Both base_loc and nloc are even since half_n and 1<<block_shift are even!
                    for (uint64_t k = 0; k + 1 < nloc; k += 2) {
                        uint8_t c0 = dec[i_start + k], c1 = dec[i_start + k + 1];
                        uint8_t v0 = (c0 < h.num_classes) ? cmap[c0] : W4_INV;
                        uint8_t v1 = (c1 < h.num_classes) ? cmap[c1] : W4_INV;
                        wdl_nib[(base_loc + k) >> 1] = static_cast<uint8_t>(v0 | (v1 << 4));
                    }
                    if (nloc & 1ULL) {
                        uint64_t k = nloc - 1;
                        uint8_t c0 = dec[i_start + k];
                        uint8_t v0 = (c0 < h.num_classes) ? cmap[c0] : W4_INV;
                        wdl_nib[(base_loc + k) >> 1] = v0;
                    }
                }
            });
        }
        for (auto& th : ths) th.join();
        loaded = true;
    }

    inline uint8_t lookup(int wk, int p1, int p2, int cs, int bk) const {
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; cs = FLIP_X[cs]; bk = FLIP_X[bk]; }
        if (has_y && (wk / COLS) >= HALF_ROWS) { wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; cs = FLIP_Y[cs]; bk = FLIP_Y[bk]; }
        int wk_id = has_y ? QUAD_ID[wk] : HALF_ID[wk];
        int coords[6]{};
        coords[0] = need_turn;
        coords[1] = wk_id;
        if (same_ab) {
            coords[2] = (pt_a == PT_P) ? PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN] : PAIR90_IDX[p1][p2];
            coords[3] = cs;
            coords[4] = bk;
        } else {
            coords[2] = (pt_a == PT_P) ? (p1 - WP_MIN) : p1;
            coords[3] = (pt_b == PT_P) ? (p2 - WP_MIN) : p2;
            coords[4] = cs;
            coords[5] = bk;
        }
        uint64_t loc = coords[h.axis_perm[0]];
        for (int i = 1; i < h.n_axes - 1; ++i) {
            int ax = h.axis_perm[i];
            loc = loc * dims[ax] + coords[ax];
        }
        return (wdl_nib[loc >> 1] >> ((loc & 1ULL) << 2)) & 0x0Fu;
    }
};

// Gather `cnt` elements starting at linear permuted index `s0` straight from `state[]` using zero-div odometer!
void gather_permuted_block(
    const std::vector<uint8_t>& state,
    const uint8_t* st_to_cls,
    const int dims[6], const uint64_t strides[6], int n_axes, const uint8_t perm[5],
    uint64_t s0, size_t cnt, uint8_t* out_blk)
{
    int pd[6]{}; uint64_t ps[6]{};
    pd[0] = dims[0]; ps[0] = strides[0];
    for (int a = 0; a < n_axes - 1; ++a) { pd[a + 1] = dims[perm[a]]; ps[a + 1] = strides[perm[a]]; }

    int c[6]{};
    uint64_t tmp = s0;
    for (int a = n_axes - 1; a >= 0; --a) {
        c[a] = static_cast<int>(tmp % pd[a]);
        tmp /= pd[a];
    }
    uint64_t orig = 0;
    for (int a = 0; a < n_axes; ++a) orig += uint64_t(c[a]) * ps[a];

    for (size_t i = 0; i < cnt; ++i) {
        out_blk[i] = st_to_cls[state[orig] & ST_MASK];
        for (int a = n_axes - 1; a >= 0; --a) {
            ++c[a];
            orig += ps[a];
            if (c[a] < pd[a]) break;
            c[a] = 0;
            orig -= uint64_t(pd[a]) * ps[a];
        }
    }
}

void compress_and_save_w5_strided(
    const fs::path& out_path,
    uint32_t flags, PieceType a, PieceType b, PieceType c,
    uint8_t wk_count, const int dims[6], const uint64_t strides[6], int n_axes,
    const std::vector<uint8_t>& state, uint64_t legal_states, bool has_cwin_or_bloss, int threads_n)
{
    auto t0 = std::chrono::steady_clock::now();
    int K = has_cwin_or_bloss ? 5 : 3;
    uint8_t map_st[8];
    for (int i = 0; i < 8; ++i) map_st[i] = WDL_INV;
    if (K == 3) {
        map_st[ST_LOSS] = 0; map_st[ST_UNK] = 1; map_st[ST_WIN] = 2;
    } else {
        map_st[ST_LOSS] = 0; map_st[ST_BLOSS] = 1; map_st[ST_UNK] = 2; map_st[ST_CWIN] = 3; map_st[ST_WIN] = 4;
    }

    uint64_t n = state.size();

    // Candidate spatial axis permutations (up to 12 key orderings)
    std::vector<std::array<uint8_t, 5>> cands;
    if (n_axes == 4) {
        cands = {{1,2,3,0,0}, {2,1,3,0,0}, {3,2,1,0,0}, {1,3,2,0,0}, {2,3,1,0,0}, {3,1,2,0,0}};
    } else if (n_axes == 5) {
        cands = {{1,2,3,4,0}, {1,3,2,4,0}, {4,1,2,3,0}, {4,2,3,1,0}, {1,4,2,3,0}, {1,4,3,2,0},
                 {2,4,3,1,0}, {2,3,4,1,0}, {1,2,4,3,0}, {3,4,2,1,0}, {4,3,2,1,0}, {2,1,3,4,0}};
    } else { // n_axes == 6
        cands = {
            {1,2,3,4,5}, {1,3,2,4,5}, {5,1,2,3,4}, {5,2,3,4,1}, {1,5,2,3,4}, {1,5,3,4,2},
            {4,1,2,3,5}, {4,5,2,3,1}, {1,4,2,3,5}, {2,3,4,5,1}, {5,1,4,2,3}, {1,2,5,3,4}
        };
    }

    uint32_t num_blks = static_cast<uint32_t>((n + W5_BLOCK_SIZE - 1) >> W5_BLOCK_SHIFT);
    std::array<uint8_t, 5> best_perm = cands[0];
    uint64_t best_est = UINT64_MAX;
    {
        std::vector<uint8_t> blk(W5_BLOCK_SIZE), bridged, packed, cbuf;
        uint32_t step = std::max<uint32_t>(1, num_blks / 16);
        for (const auto& p : cands) {
            uint64_t est = 0;
            for (uint32_t bl = 0; bl < num_blks; bl += step) {
                uint64_t s0 = uint64_t(bl) << W5_BLOCK_SHIFT;
                size_t cnt = std::min<uint64_t>(W5_BLOCK_SIZE, n - s0);
                gather_permuted_block(state, map_st, dims, strides, n_axes, p.data(), s0, cnt, blk.data());
                bridge_fill(blk.data(), cnt, 0, bridged);
                pack_base35(bridged.data(), cnt, K, packed);
                est += zstd_compress_fast(packed.data(), packed.size(), 3, cbuf);
            }
            if (est < best_est) { best_est = est; best_perm = p; }
        }
    }

    // Parallel 16-thread adaptive 1C compression + 100% round-trip block decode verification
    std::vector<std::vector<uint8_t>> blk_comp(num_blks);
    std::atomic<uint32_t> next_blk{0};
    int nt = std::max(1, std::min(threads_n, (int)num_blks));
    std::vector<std::thread> ths;
    for (int t = 0; t < nt; ++t) {
        ths.emplace_back([&]() {
            std::vector<uint8_t> blk(W5_BLOCK_SIZE), bridged, packed, rle, sparse, cbuf_tmp, cbuf_fin;
            while (true) {
                uint32_t bl = next_blk.fetch_add(1);
                if (bl >= num_blks) break;
                uint64_t s0 = uint64_t(bl) << W5_BLOCK_SHIFT;
                size_t cnt = std::min<uint64_t>(W5_BLOCK_SIZE, n - s0);
                gather_permuted_block(state, map_st, dims, strides, n_axes, best_perm.data(), s0, cnt, blk.data());

                uint64_t freq[5]{};
                uint64_t lcnt = 0;
                for (size_t i = 0; i < cnt; ++i) if (blk[i] != WDL_INV) { ++freq[blk[i]]; ++lcnt; }
                int maj = 0;
                for (int k = 1; k < K; ++k) if (freq[k] > freq[maj]) maj = k;
                uint64_t exc = lcnt - freq[maj];

                if (exc == 0) {
                    blk_comp[bl] = {W5MODE_CONST, static_cast<uint8_t>(maj)};
                } else {
                    bridge_fill(blk.data(), cnt, static_cast<uint8_t>(maj), bridged);
                    size_t best_sz = 1 + zstd_compress_fast(bridged.data(), cnt, 3, cbuf_tmp);
                    uint8_t best_m = W5MODE_RAW;

                    pack_base35(bridged.data(), cnt, K, packed);
                    size_t sz_pack = 1 + zstd_compress_fast(packed.data(), packed.size(), 3, cbuf_tmp);
                    if (sz_pack < best_sz) { best_sz = sz_pack; best_m = W5MODE_BASE35; }

                    rle.clear();
                    for (size_t i = 0; i < cnt; ) {
                        uint8_t v = bridged[i];
                        size_t j = i + 1;
                        while (j < cnt && bridged[j] == v) ++j;
                        rle.push_back(v);
                        put_uvarint(rle, static_cast<uint32_t>(j - i - 1));
                        i = j;
                    }
                    size_t sz_rle = 1 + zstd_compress_fast(rle.data(), rle.size(), 3, cbuf_tmp);
                    if (sz_rle < best_sz) { best_sz = sz_rle; best_m = W5MODE_RLE; }

                    if (exc * 4 <= cnt) {
                        sparse.clear();
                        uint32_t prev = 0;
                        for (size_t i = 0; i < cnt; ++i) {
                            if (blk[i] != WDL_INV && blk[i] != maj) {
                                uint32_t gap = static_cast<uint32_t>(i) - prev;
                                prev = static_cast<uint32_t>(i);
                                uint32_t alt = (blk[i] > maj) ? (blk[i] - 1) : blk[i];
                                put_uvarint(sparse, (K == 3) ? ((gap << 1) | alt) : ((gap << 2) | alt));
                            }
                        }
                        size_t sz_sp = 2 + zstd_compress_fast(sparse.data(), sparse.size(), 3, cbuf_tmp);
                        if (sz_sp < best_sz) { best_sz = sz_sp; best_m = W5MODE_SPARSE; }
                    }

                    const std::vector<uint8_t>& win_src =
                        (best_m == W5MODE_RAW) ? bridged :
                        (best_m == W5MODE_BASE35) ? packed :
                        (best_m == W5MODE_RLE) ? rle : sparse;
                    zstd_compress_fast(win_src.data(), win_src.size(), 19, cbuf_fin);

                    auto& dst = blk_comp[bl];
                    dst.push_back(best_m);
                    if (best_m == W5MODE_SPARSE) dst.push_back(static_cast<uint8_t>(maj));
                    dst.insert(dst.end(), cbuf_fin.begin(), cbuf_fin.end());
                }

                // 100% lossless round-trip check
                auto dec = decode_w5_block(blk_comp[bl].data(), blk_comp[bl].size(), cnt, K);
                for (size_t i = 0; i < cnt; ++i) {
                    if (blk[i] != WDL_INV && dec[i] != blk[i]) {
                        std::fprintf(stderr, "W5 block roundtrip fail bl=%u i=%zu\n", bl, i);
                        std::abort();
                    }
                }
            }
        });
    }
    for (auto& th : ths) th.join();

    std::vector<uint64_t> offsets(num_blks + 1, 0);
    uint64_t cur = 0;
    for (uint32_t bl = 0; bl < num_blks; ++bl) {
        offsets[bl] = cur;
        cur += blk_comp[bl].size();
    }
    offsets[num_blks] = cur;

    Mmw5Header h{};
    std::memcpy(h.magic, "MMW5414\0", 8);
    h.version = 1;
    h.flags = flags;
    h.pt_a = static_cast<uint8_t>(a);
    h.pt_b = static_cast<uint8_t>(b);
    h.pt_c = static_cast<uint8_t>(c);
    h.num_classes = static_cast<uint8_t>(K);
    h.wk_count = wk_count;
    h.block_shift = W5_BLOCK_SHIFT;
    h.n_axes = static_cast<uint8_t>(n_axes);
    for (int i = 0; i < 5; ++i) h.axis_perm[i] = best_perm[i];
    h.num_states = n;
    h.legal_states = legal_states;
    h.num_blocks = num_blks;
    h.zstd_level = 19;
    h.total_comp_bytes = cur;

    fs::path tmp = out_path; tmp += ".tmp";
    std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
    if (!f) { std::perror("fopen .mmw5.tmp"); std::abort(); }
    if (std::fwrite(&h, 1, sizeof(h), f) != sizeof(h) ||
        std::fwrite(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size()) std::abort();
    for (uint32_t bl = 0; bl < num_blks; ++bl) {
        if (!blk_comp[bl].empty() && std::fwrite(blk_comp[bl].data(), 1, blk_comp[bl].size(), f) != blk_comp[bl].size()) std::abort();
    }
    std::fclose(f);
    std::error_code ec;
    fs::rename(tmp, out_path, ec);
    if (ec) { fs::remove(out_path, ec); fs::rename(tmp, out_path); }

    double cs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    uint64_t file_sz = sizeof(h) + offsets.size() * 8 + cur;
    std::printf("     compressed %.3f MB (%.4f b/pos, K=%d) in %.2fs\n",
                file_sz / 1048576.0, (file_sz * 8.0) / std::max<uint64_t>(1, legal_states), K, cs);
    std::fflush(stdout);
}

void compress_and_save_w5(
    const fs::path& out_path,
    uint32_t flags, PieceType a, PieceType b, PieceType c,
    uint8_t wk_count, const int dims[6], int n_axes,
    const std::vector<uint8_t>& state, uint64_t legal_states, bool has_cwin_or_bloss, int threads_n)
{
    uint64_t strides[6]{};
    strides[n_axes - 1] = 1;
    for (int ax = n_axes - 2; ax >= 0; --ax) strides[ax] = strides[ax + 1] * dims[ax + 1];
    compress_and_save_w5_strided(out_path, flags, a, b, c, wk_count, dims, strides, n_axes, state, legal_states, has_cwin_or_bloss, threads_n);
}

bool verify_w5_header_quick(const fs::path& p) {
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) return false;
    Mmw5Header h{};
    bool ok = (std::fread(&h, 1, sizeof(h), f) == sizeof(h));
    std::fclose(f);
    return ok && std::memcmp(h.magic, "MMW5414\0", 8) == 0 && h.version == 1;
}

// =========================================================================
// Helper: Parallel chunk loop & atomic OR
// =========================================================================
inline void atomic_or_u8(std::vector<uint8_t>& vec, uint64_t idx, uint8_t bits) {
    __atomic_fetch_or(&vec[idx], bits, __ATOMIC_RELAXED);
}

inline void parallel_chunks(uint64_t n, int threads_n, const std::function<void(uint64_t c0, uint64_t c1, uint64_t cid)>& fn) {
    uint64_t num_chunks = (n + CHUNK_SZ - 1) / CHUNK_SZ;
    std::atomic<uint64_t> next_c{0};
    int nt = std::max(1, std::min<int>(threads_n, static_cast<int>(num_chunks)));
    std::vector<std::thread> ths;
    for (int t = 0; t < nt; ++t) {
        ths.emplace_back([&]() {
            while (true) {
                uint64_t cid = next_c.fetch_add(1);
                if (cid >= num_chunks) break;
                uint64_t c0 = cid * CHUNK_SZ;
                uint64_t c1 = std::min(n, c0 + CHUNK_SZ);
                fn(c0, c1, cid);
            }
        });
    }
    for (auto& th : ths) th.join();
}

// =========================================================================
// 3-vs-2 Solver: White (K + A + B) vs Black (K + C), A <= B, not Q+Q
// =========================================================================
struct Solver3v2 {
    PieceType pt_a, pt_b, pt_c;
    bool royal_a, royal_c, same_ab, has_y_sym;
    int wk_n, n_axes;
    int dims[6]{};
    uint64_t half_n5 = 0, n5 = 0;

    explicit Solver3v2(PieceType a, PieceType b, PieceType c) : pt_a(a), pt_b(b), pt_c(c) {
        royal_a = (a == PT_Q);
        royal_c = (c == PT_Q);
        same_ab = (a == b);
        has_y_sym = !(royal_a || royal_c);
        wk_n = has_y_sym ? 25 : 50;
        if (same_ab) {
            n_axes = 5;
            dims[0] = 2; dims[1] = wk_n; dims[2] = PAIR90_N; dims[3] = S; dims[4] = S;
            half_n5 = uint64_t(wk_n) * PAIR90_N * S * S;
        } else {
            n_axes = 6;
            dims[0] = 2; dims[1] = wk_n; dims[2] = S; dims[3] = S; dims[4] = S; dims[5] = S;
            half_n5 = uint64_t(wk_n) * S * S * S * S;
        }
        n5 = 2ULL * half_n5;
    }

    inline uint64_t encode(int wk, int p1, int p2, int cs, int bk, int turn) const {
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; cs = FLIP_X[cs]; bk = FLIP_X[bk]; }
        if (has_y_sym && (wk / COLS) >= HALF_ROWS) { wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; cs = FLIP_Y[cs]; bk = FLIP_Y[bk]; }
        int wk_id = has_y_sym ? QUAD_ID[wk] : HALF_ID[wk];
        if (same_ab) {
            uint64_t local = (((uint64_t(wk_id) * PAIR90_N + PAIR90_IDX[p1][p2]) * S + cs) * S) + bk;
            return uint64_t(turn) * half_n5 + local;
        }
        uint64_t local = ((((uint64_t(wk_id) * S + p1) * S + p2) * S + cs) * S) + bk;
        return uint64_t(turn) * half_n5 + local;
    }

    inline void decode(uint64_t idx, int& wk, int& p1, int& p2, int& cs, int& bk, int& turn) const {
        turn = (idx >= half_n5) ? 1 : 0;
        uint64_t l = idx - uint64_t(turn) * half_n5;
        bk = static_cast<int>(l % S); l /= S;
        cs = static_cast<int>(l % S); l /= S;
        if (same_ab) {
            int pc = static_cast<int>(l % PAIR90_N); l /= PAIR90_N;
            p1 = PAIR90_A[pc]; p2 = PAIR90_B[pc];
        } else {
            p2 = static_cast<int>(l % S); l /= S;
            p1 = static_cast<int>(l % S); l /= S;
        }
        wk = has_y_sym ? QUAD_SQ[l] : HALF_SQ[l];
    }

    inline bool w_k_pow(int wk, int p1) const { return royal_a && !on_rank0(wk) && on_rank0(p1); }
    inline bool w_q_pow(int wk, int p1) const { return royal_a && !on_rank0(p1) && on_rank0(wk); }
    inline bool b_k_pow(int bk, int cs) const { return royal_c && !on_rank9(bk) && on_rank9(cs); }
    inline bool b_q_pow(int bk, int cs) const { return royal_c && !on_rank9(cs) && on_rank9(bk); }

    inline bool black_in_check(int wk, int p1, int p2, int cs, int bk) const {
        if (royal_c) return false;
        if (royal_a) {
            return piece_attacks(PT_K, wk, bk, w_k_pow(wk, p1), p1, p2, cs) ||
                   piece_attacks(PT_Q, p1, bk, w_q_pow(wk, p1), wk, p2, cs) ||
                   piece_attacks(pt_b, p2, bk, false, wk, p1, cs);
        }
        return K_ADJ[wk][bk] ||
               piece_attacks(pt_a, p1, bk, false, wk, p2, cs) ||
               piece_attacks(pt_b, p2, bk, false, wk, p1, cs);
    }

    inline bool white_in_check(int wk, int p1, int p2, int cs, int bk) const {
        if (royal_a) return false;
        if (royal_c) {
            return piece_attacks(PT_K, bk, wk, b_k_pow(bk, cs), cs, p1, p2) ||
                   piece_attacks(PT_Q, cs, wk, b_q_pow(bk, cs), bk, p1, p2);
        }
        return K_ADJ[bk][wk] || piece_attacks(pt_c, cs, wk, false, bk, p1, p2);
    }

    static inline uint8_t probe_2v2(const DepTable4& tb, PieceType wpt, PieceType bpt, int wk, int wa, int bk, int bb, int turn) {
        if (wpt <= bpt) return tb.lookup_2v2(wk, wa, bk, bb, turn);
        return tb.lookup_2v2(FLIP_Y[bk], FLIP_Y[bb], FLIP_Y[wk], FLIP_Y[wa], 1 - turn);
    }

    void solve_and_save(const fs::path& tb4_dir, const fs::path& out_path, int threads_n) {
        auto t0 = std::chrono::steady_clock::now();
        std::string stem = (std::string("K") + pt_char(pt_a) + pt_char(pt_b) + "_K" + pt_char(pt_c));
        std::printf("[5pc 3v2] Loading 4pc deps for %s (%llu states)...\n", stem.c_str(), (unsigned long long)n5);
        std::fflush(stdout);

        // Load only the 2..3 required 4pc tables into tiny ~150 MB WDL5 tables
        DepTable4 dep3v1_ab;
        dep3v1_ab.load(tb4_dir, true, pt_a, pt_b);
        DepTable4 dep2v2_bc;
        { PieceType x = std::min(pt_b, pt_c), y = std::max(pt_b, pt_c); dep2v2_bc.load(tb4_dir, false, x, y); }
        std::unique_ptr<DepTable4> dep2v2_ac_ptr;
        if (!same_ab && !(royal_a && pt_b == PT_Q)) {
            if (pt_a != PT_Q) {
                dep2v2_ac_ptr = std::make_unique<DepTable4>();
                PieceType x = std::min(pt_a, pt_c), y = std::max(pt_a, pt_c);
                dep2v2_ac_ptr->load(tb4_dir, false, x, y);
            }
        }
        const DepTable4* dep2v2_ac = nullptr;
        DepTable4 dep2v2_qc;
        if (same_ab) dep2v2_ac = &dep2v2_bc;
        else if (royal_a) {
            PieceType x = std::min(PT_Q, pt_c), y = std::max(PT_Q, pt_c);
            dep2v2_qc.load(tb4_dir, false, x, y);
            dep2v2_ac = &dep2v2_qc;
        } else {
            dep2v2_ac = dep2v2_ac_ptr.get();
        }

        // Helper: visit all legal captures of `idx` and return outcome for MOVER (`ov` in {W4_LOSS..W4_WIN})
        auto eval_captures = [&](int wk, int p1, int p2, int cs, int bk, int turn, auto&& on_cap) {
            uint8_t land = 0;
            if (turn == WHITE) {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                if (piece_capture_dest(PT_K, wk, cs, wkp, p1, p2, bk, land)) {
                    if (royal_a || !K_ADJ[bk][land]) on_cap(dep3v1_ab.lookup_3v1(land, p1, p2, bk, BLACK));
                }
                if (piece_capture_dest(pt_a, p1, cs, wqp, wk, p2, bk, land)) {
                    if (royal_a || !K_ADJ[bk][wk]) on_cap(dep3v1_ab.lookup_3v1(wk, land, p2, bk, BLACK));
                }
                if (piece_capture_dest(pt_b, p2, cs, false, wk, p1, bk, land)) {
                    if (royal_a || !K_ADJ[bk][wk]) on_cap(dep3v1_ab.lookup_3v1(wk, p1, land, bk, BLACK));
                }
                if (royal_c) {
                    if (piece_capture_dest(PT_K, wk, bk, wkp, p1, p2, cs, land)) {
                        if (royal_a || !K_ADJ[cs][land]) on_cap(dep3v1_ab.lookup_3v1(land, p1, p2, cs, BLACK));
                    }
                    if (piece_capture_dest(pt_a, p1, bk, wqp, wk, p2, cs, land)) {
                        if (royal_a || !K_ADJ[cs][wk]) on_cap(dep3v1_ab.lookup_3v1(wk, land, p2, cs, BLACK));
                    }
                    if (piece_capture_dest(pt_b, p2, bk, false, wk, p1, cs, land)) {
                        if (royal_a || !K_ADJ[cs][wk]) on_cap(dep3v1_ab.lookup_3v1(wk, p1, land, cs, BLACK));
                    }
                }
            } else {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                // BK captures p1, p2, wk
                if (piece_capture_dest(PT_K, bk, p1, bkp, wk, p2, cs, land)) {
                    bool ok = royal_c || !(royal_a ? (K_ADJ[wk][land] || piece_attacks(pt_b, p2, land, false, wk, cs))
                                                   : (K_ADJ[wk][land] || piece_attacks(pt_b, p2, land, false, wk, cs)));
                    if (ok) on_cap(probe_2v2(dep2v2_bc, pt_b, pt_c, wk, p2, land, cs, WHITE));
                }
                if (piece_capture_dest(PT_K, bk, p2, bkp, wk, p1, cs, land)) {
                    bool ok = royal_c || !(piece_attacks(PT_K, wk, land, wkp, p1, cs) ||
                                           piece_attacks(pt_a, p1, land, wqp, wk, cs));
                    if (ok) on_cap(probe_2v2(*dep2v2_ac, pt_a, pt_c, wk, p1, land, cs, WHITE));
                }
                if (royal_a && piece_capture_dest(PT_K, bk, wk, bkp, p1, p2, cs, land)) {
                    bool ok = royal_c || !(K_ADJ[p1][land] || piece_attacks(pt_b, p2, land, false, p1, cs));
                    if (ok) on_cap(probe_2v2(dep2v2_bc, pt_b, pt_c, p1, p2, land, cs, WHITE));
                }
                // C captures p1, p2, wk
                if (piece_capture_dest(pt_c, cs, p1, bqp, wk, p2, bk, land)) {
                    bool ok = royal_c || !(K_ADJ[wk][bk] || piece_attacks(pt_b, p2, bk, false, wk, land));
                    if (ok) on_cap(probe_2v2(dep2v2_bc, pt_b, pt_c, wk, p2, bk, land, WHITE));
                }
                if (piece_capture_dest(pt_c, cs, p2, bqp, wk, p1, bk, land)) {
                    bool ok = royal_c || !(piece_attacks(PT_K, wk, bk, wkp, p1, land) ||
                                           piece_attacks(pt_a, p1, bk, wqp, wk, land));
                    if (ok) on_cap(probe_2v2(*dep2v2_ac, pt_a, pt_c, wk, p1, bk, land, WHITE));
                }
                if (royal_a && piece_capture_dest(pt_c, cs, wk, bqp, p1, p2, bk, land)) {
                    bool ok = royal_c || !(K_ADJ[p1][bk] || piece_attacks(pt_b, p2, bk, false, p1, land));
                    if (ok) on_cap(probe_2v2(dep2v2_bc, pt_b, pt_c, p1, p2, bk, land, WHITE));
                }
            }
        };

        // WAIT: double-check `dep3v1_ab.lookup_3v1` ordering when `same_ab && pt_a == pt_b` and `p1` moves to `land` (`land > p2` possible!):
        // Look! `lookup_3v1` computes `PAIR90_IDX[p1][p2]`, which is SYMMETRIC (`PAIR90_IDX[a][b] == PAIR90_IDX[b][a]`)!
        // Look at line 178 of mmtb_gen.cc: `PAIR90_IDX[a][b] = PAIR90_IDX[b][a] = p90;`!
        // So `dep3v1_ab.lookup_3v1(wk, land, p2, bk, BLACK)` works for BOTH `land < p2` and `land > p2`!! Clean!!

        std::vector<uint8_t> state(n5, ST_INV);
        uint64_t num_chunks = (n5 + CHUNK_SZ - 1) / CHUNK_SZ;
        std::vector<std::atomic<uint8_t>> chunk_active(num_chunks);
        for (uint64_t c = 0; c < num_chunks; ++c) chunk_active[c].store(0, std::memory_order_relaxed);
        std::atomic<uint64_t> legal_cnt{0};
        std::atomic<bool> has_4pc_cursed{false};

        // Init pass
        parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
            uint8_t mv[32];
            uint64_t loc_legal = 0;
            bool loc_cursed = false;
            uint8_t c_act = 0;

            for (uint64_t idx = c0; idx < c1; ++idx) {
                int wk, p1, p2, cs, bk, turn;
                decode(idx, wk, p1, p2, cs, bk, turn);
                if (wk == p1 || wk == p2 || wk == cs || wk == bk ||
                    p1 == p2 || p1 == cs || p1 == bk ||
                    p2 == cs || p2 == bk || cs == bk) continue;
                if (turn == WHITE ? black_in_check(wk, p1, p2, cs, bk) : white_in_check(wk, p1, p2, cs, bk)) continue;
                ++loc_legal;

                bool has_win_cap = false, has_no_loss_p1 = false, has_loss_cap = false;
                eval_captures(wk, p1, p2, cs, bk, turn, [&](uint8_t ov) {
                    if (ov == W4_LOSS) has_win_cap = true;
                    if (ov != W4_WIN) has_no_loss_p1 = true;
                    if (ov == W4_BLOSS || ov == W4_CWIN) loc_cursed = true;
                    if (ov == W4_WIN) has_loss_cap = true;
                });

                if (has_win_cap) {
                    state[idx] = ST_UNK | F_NEXT; // becomes ST_WIN | F_FRONTIER at end of k=1
                    c_act |= CF_NEXT;
                    continue;
                }
                if (has_no_loss_p1) {
                    state[idx] = ST_UNK | F_NO_LOSS;
                    continue;
                }

                // Check if this state has ZERO quiet legal moves
                bool has_quiet = false;
                int cnt = 0;
                if (turn == WHITE) {
                    bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                    gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, cs, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!white_in_check(mv[k], p1, p2, cs, bk)) { has_quiet = true; break; }
                    if (!has_quiet) {
                        gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, mv[k], p2, cs, bk)) { has_quiet = true; break; }
                    }
                    if (!has_quiet) {
                        gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, p1, mv[k], cs, bk)) { has_quiet = true; break; }
                    }
                } else {
                    bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                    gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, cs, mv[k])) { has_quiet = true; break; }
                    if (!has_quiet) {
                        gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, mv[k], bk)) { has_quiet = true; break; }
                    }
                }

                if (!has_quiet) {
                    if (has_loss_cap) { state[idx] = ST_UNK | F_CAND; c_act |= CF_CAND; } // DTZ=1 loss -> finalized at end of k=1
                    else { state[idx] = ST_LOSS | F_FRONTIER; c_act |= CF_FRONT; } // DTZ=0 terminal loss!
                } else {
                    state[idx] = ST_UNK;
                }
            }
            legal_cnt.fetch_add(loc_legal, std::memory_order_relaxed);
            if (loc_cursed) has_4pc_cursed.store(true, std::memory_order_relaxed);
            if (c_act) chunk_active[cid].store(c_act, std::memory_order_relaxed);
        });

        auto emit_quiet_preds = [&](int wk, int p1, int p2, int cs, int bk, int turn, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            if (turn == BLACK) {
                // Predecessor was WHITE moving wk, p1, or p2 quietly
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                auto emit_wk_in = [&](int cur_wk, int cur_p1, int cur_p2, int cur_cs, int cur_bk) {
                    bool kp = w_k_pow(cur_wk, cur_p1);
                    gen_quiet_nonpawn(PT_K, cur_wk, kp, cur_p1, cur_p2, cur_cs, cur_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (has_y_sym && (old_wk / COLS) >= HALF_ROWS) continue;
                        if (kp && on_rank0(old_wk) && !K_ADJ[cur_wk][old_wk]) continue;
                        fn(encode(old_wk, cur_p1, cur_p2, cur_cs, cur_bk, WHITE));
                    }
                    if (royal_a && on_rank0(cur_wk) && on_rank0(cur_p1)) {
                        gen_quiet_nonpawn(PT_K, cur_wk, true, cur_p1, cur_p2, cur_cs, cur_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[cur_wk][old_wk]) fn(encode(old_wk, cur_p1, cur_p2, cur_cs, cur_bk, WHITE));
                        }
                    }
                };
                emit_wk_in(wk, p1, p2, cs, bk);
                if (royal_a ? ((wk % COLS) <= 3) : ((wk % COLS) == 3)) {
                    emit_wk_in(FLIP_X[wk], FLIP_X[p1], FLIP_X[p2], FLIP_X[cs], FLIP_X[bk]);
                }
                if (has_y_sym) {
                    if ((wk / COLS) == 4) emit_wk_in(FLIP_Y[wk], FLIP_Y[p1], FLIP_Y[p2], FLIP_Y[cs], FLIP_Y[bk]);
                    if ((wk % COLS) == 3 && (wk / COLS) == 4)
                        emit_wk_in(FLIP_Y[FLIP_X[wk]], FLIP_Y[FLIP_X[p1]], FLIP_Y[FLIP_X[p2]], FLIP_Y[FLIP_X[cs]], FLIP_Y[FLIP_X[bk]]);
                }

                // P1 moved
                gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_p1 = mv2[k];
                    if (wqp && on_rank0(old_p1) && !K_ADJ[p1][old_p1]) continue;
                    fn(encode(wk, old_p1, p2, cs, bk, WHITE));
                }
                if (royal_a && on_rank0(p1) && on_rank0(wk)) {
                    gen_quiet_nonpawn(PT_Q, p1, true, wk, p2, cs, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_p1 = mv2[k];
                        if (!on_rank0(old_p1) && !K_ADJ[p1][old_p1]) fn(encode(wk, old_p1, p2, cs, bk, WHITE));
                    }
                }
                // P2 moved
                gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(encode(wk, p1, mv2[k], cs, bk, WHITE));
            } else {
                // Predecessor was BLACK moving bk or cs quietly
                bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_bk = mv2[k];
                    if (bkp && on_rank9(old_bk) && !K_ADJ[bk][old_bk]) continue;
                    fn(encode(wk, p1, p2, cs, old_bk, BLACK));
                }
                if (royal_c && on_rank9(bk) && on_rank9(cs)) {
                    gen_quiet_nonpawn(PT_K, bk, true, wk, p1, p2, cs, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_bk = mv2[k];
                        if (!on_rank9(old_bk) && !K_ADJ[bk][old_bk]) fn(encode(wk, p1, p2, cs, old_bk, BLACK));
                    }
                }
                gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_cs = mv2[k];
                    if (bqp && on_rank9(old_cs) && !K_ADJ[cs][old_cs]) continue;
                    fn(encode(wk, p1, p2, old_cs, bk, BLACK));
                }
                if (royal_c && on_rank9(cs) && on_rank9(bk)) {
                    gen_quiet_nonpawn(PT_Q, cs, true, wk, p1, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_cs = mv2[k];
                        if (!on_rank9(old_cs) && !K_ADJ[cs][old_cs]) fn(encode(wk, p1, p2, old_cs, bk, BLACK));
                    }
                }
            }
        };

        auto run_passes = [&](int start_k, int max_k, uint8_t win_st, uint8_t loss_st, uint8_t req_child_st_mask, bool check_k1_init) -> int {
            int last_active_k = start_k - 1;
            for (int k = start_k; k <= max_k; ++k) {
                // Step 1 & 2 over active CF_FRONT chunks
                parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    if (!(chunk_active[cid].load(std::memory_order_relaxed) & CF_FRONT)) return;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if (!(s & F_FRONTIER)) continue;
                        uint8_t st = s & ST_MASK;
                        int wk, p1, p2, cs, bk, turn;
                        decode(idx, wk, p1, p2, cs, bk, turn);
                        if (st == ST_LOSS || st == ST_BLOSS) {
                            emit_quiet_preds(wk, p1, p2, cs, bk, turn, [&](uint64_t pre) {
                                uint8_t ps = state[pre];
                                if ((ps & ST_MASK) == ST_UNK && !(ps & F_NEXT)) {
                                    atomic_or_u8(state, pre, F_NEXT);
                                    uint64_t pcid = pre / CHUNK_SZ;
                                    if (!(chunk_active[pcid].load(std::memory_order_relaxed) & CF_NEXT))
                                        chunk_active[pcid].fetch_or(CF_NEXT, std::memory_order_relaxed);
                                }
                            });
                        } else if (st == ST_WIN || st == ST_CWIN) {
                            emit_quiet_preds(wk, p1, p2, cs, bk, turn, [&](uint64_t pre) {
                                uint8_t ps = state[pre];
                                if ((ps & ST_MASK) == ST_UNK && !(ps & F_NO_LOSS) && !(ps & F_CAND)) {
                                    atomic_or_u8(state, pre, F_CAND);
                                    uint64_t pcid = pre / CHUNK_SZ;
                                    if (!(chunk_active[pcid].load(std::memory_order_relaxed) & CF_CAND))
                                        chunk_active[pcid].fetch_or(CF_CAND, std::memory_order_relaxed);
                                }
                            });
                        }
                    }
                });

                // Step 3a (finalize F_CAND strictly before promoting F_NEXT!) & clear old F_FRONTIER
                std::atomic<uint64_t> step_changes{0};
                parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    uint8_t cf = chunk_active[cid].load(std::memory_order_relaxed);
                    if (!(cf & (CF_FRONT | CF_CAND))) return;
                    uint8_t mv[32];
                    uint64_t ch = 0;
                    bool clear_front = (cf & CF_FRONT) != 0;
                    bool check_cand = (cf & CF_CAND) != 0;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if (clear_front && (s & F_FRONTIER)) { s &= ~F_FRONTIER; state[idx] = s; }
                        if (check_cand && (s & ST_MASK) == ST_UNK && (s & F_CAND)) {
                            int wk, p1, p2, cs, bk, turn;
                            decode(idx, wk, p1, p2, cs, bk, turn);
                            bool all_win = true;
                            int cnt = 0;
                            if (turn == WHITE) {
                                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, cs, bk, mv, cnt);
                                for (int i = 0; i < cnt && all_win; ++i) {
                                    if (!white_in_check(mv[i], p1, p2, cs, bk)) {
                                        uint8_t cst = state[encode(mv[i], p1, p2, cs, bk, BLACK)] & ST_MASK;
                                        if (!(req_child_st_mask & (1u << cst))) all_win = false;
                                    }
                                }
                                if (all_win) {
                                    gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i) {
                                        if (!white_in_check(wk, mv[i], p2, cs, bk)) {
                                            uint8_t cst = state[encode(wk, mv[i], p2, cs, bk, BLACK)] & ST_MASK;
                                            if (!(req_child_st_mask & (1u << cst))) all_win = false;
                                        }
                                    }
                                }
                                if (all_win) {
                                    gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i) {
                                        if (!white_in_check(wk, p1, mv[i], cs, bk)) {
                                            uint8_t cst = state[encode(wk, p1, mv[i], cs, bk, BLACK)] & ST_MASK;
                                            if (!(req_child_st_mask & (1u << cst))) all_win = false;
                                        }
                                    }
                                }
                            } else {
                                bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                                gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv, cnt);
                                for (int i = 0; i < cnt && all_win; ++i) {
                                    if (!black_in_check(wk, p1, p2, cs, mv[i])) {
                                        uint8_t cst = state[encode(wk, p1, p2, cs, mv[i], WHITE)] & ST_MASK;
                                        if (!(req_child_st_mask & (1u << cst))) all_win = false;
                                    }
                                }
                                if (all_win) {
                                    gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i) {
                                        if (!black_in_check(wk, p1, p2, mv[i], bk)) {
                                            uint8_t cst = state[encode(wk, p1, p2, mv[i], bk, WHITE)] & ST_MASK;
                                            if (!(req_child_st_mask & (1u << cst))) all_win = false;
                                        }
                                    }
                                }
                            }
                            if (all_win) {
                                state[idx] = loss_st | F_FRONTIER;
                                ++ch;
                            } else {
                                state[idx] &= ~F_CAND;
                            }
                        }
                    }
                    uint8_t next_cf = (cf & CF_NEXT) | (ch ? CF_FRONT : 0);
                    chunk_active[cid].store(next_cf, std::memory_order_relaxed);
                    if (ch) step_changes.fetch_add(ch, std::memory_order_relaxed);
                });

                // Step 3b: promote F_NEXT -> win_st | F_FRONTIER (safe in parallel!)
                parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    uint8_t cf = chunk_active[cid].load(std::memory_order_relaxed);
                    if (!(cf & CF_NEXT)) return;
                    uint64_t ch = 0;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if ((s & ST_MASK) == ST_UNK && (s & F_NEXT)) {
                            state[idx] = win_st | F_FRONTIER;
                            ++ch;
                        }
                    }
                    uint8_t next_cf = (cf & ~CF_NEXT) | (ch ? CF_FRONT : 0);
                    chunk_active[cid].store(next_cf, std::memory_order_relaxed);
                    if (ch) step_changes.fetch_add(ch, std::memory_order_relaxed);
                });

                uint64_t tot_ch = step_changes.load();
                if (tot_ch == 0 && (!check_k1_init || k > 1)) break;
                last_active_k = k;
            }
            return last_active_k;
        };

        int p1_last_k = run_passes(1, 150, ST_WIN, ST_LOSS, (1u << ST_WIN), true);
        bool need_p2 = (p1_last_k == 150) || has_4pc_cursed.load();
        int p2_last_k = p1_last_k;
        if (need_p2) {
            // Transition ST_UNK states to Phase 2 (>150 plies: CWIN / BLOSS)
            parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                uint8_t add_cf = 0;
                for (uint64_t idx = c0; idx < c1; ++idx) {
                    uint8_t s = state[idx];
                    if ((s & ST_MASK) != ST_UNK) {
                        if (p1_last_k == 150 && (s & F_FRONTIER)) state[idx] = s | F_DTZ150;
                        continue;
                    }
                    uint8_t new_s = ST_UNK;
                    bool has_draw_cap = false, has_cwin_cap = false;
                    int wk, p1, p2, cs, bk, turn;
                    decode(idx, wk, p1, p2, cs, bk, turn);
                    eval_captures(wk, p1, p2, cs, bk, turn, [&](uint8_t ov) {
                        if (ov == W4_DRAW) has_draw_cap = true;
                        else if (ov == W4_BLOSS) has_cwin_cap = true;
                    });
                    if (has_cwin_cap) { new_s |= F_NEXT; add_cf |= CF_NEXT; }
                    else if (has_draw_cap) new_s |= F_NO_LOSS;
                    else { new_s |= F_CAND; add_cf |= CF_CAND; }
                    state[idx] = new_s;
                }
                if (add_cf) chunk_active[cid].fetch_or(add_cf, std::memory_order_relaxed);
            });
            p2_last_k = run_passes(151, 2000, ST_CWIN, ST_BLOSS, (1u << ST_WIN) | (1u << ST_CWIN), false);
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();

        // 100% Parallel Forward-Bellman Verification!
        std::atomic<uint64_t> counts[6]{};
        parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t) {
            uint8_t mv[32];
            uint64_t lc[6]{};
            for (uint64_t i = c0; i < c1; ++i) {
                uint8_t st = state[i] & ST_MASK;
                ++lc[st];
                if (st == ST_INV) continue;
                int wk, p1, p2, cs, bk, turn;
                decode(i, wk, p1, p2, cs, bk, turn);

                bool has_win = false, has_cw_or_win = false, has_non_loss = false;
                bool all_win = true, all_cw_or_win = true;
                int total_deg = 0;

                auto cons_cap = [&](uint8_t ov) {
                    ++total_deg;
                    if (ov == W4_LOSS) { has_win = true; has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false; }
                    else if (ov == W4_BLOSS) { has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false; }
                    else if (ov == W4_DRAW) { has_non_loss = true; all_win = false; all_cw_or_win = false; }
                    else if (ov == W4_CWIN) { all_win = false; }
                    else if (ov == W4_WIN) { /* genuine loss */ }
                };
                auto cons_q = [&](uint8_t raw) {
                    uint8_t cst = raw & ST_MASK;
                    bool dtz150 = (raw & F_DTZ150) != 0;
                    ++total_deg;
                    if (cst == ST_LOSS) {
                        if (!dtz150) has_win = true;
                        has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false;
                    } else if (cst == ST_BLOSS) {
                        has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false;
                    } else if (cst == ST_UNK) {
                        has_non_loss = true; all_win = false; all_cw_or_win = false;
                    } else if (cst == ST_CWIN) {
                        all_win = false;
                    } else if (cst == ST_WIN) {
                        if (dtz150) all_win = false;
                    } else std::abort();
                };

                eval_captures(wk, p1, p2, cs, bk, turn, cons_cap);
                int cnt = 0;
                if (turn == WHITE) {
                    bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                    gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, cs, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!white_in_check(mv[k], p1, p2, cs, bk)) cons_q(state[encode(mv[k], p1, p2, cs, bk, BLACK)]);
                    gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, mv[k], p2, cs, bk)) cons_q(state[encode(wk, mv[k], p2, cs, bk, BLACK)]);
                    gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, p1, mv[k], cs, bk)) cons_q(state[encode(wk, p1, mv[k], cs, bk, BLACK)]);
                } else {
                    bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                    gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, cs, mv[k])) cons_q(state[encode(wk, p1, p2, cs, mv[k], WHITE)]);
                    gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, mv[k], bk)) cons_q(state[encode(wk, p1, p2, mv[k], bk, WHITE)]);
                }

                bool ok = true;
                if (st == ST_WIN) ok = has_win;
                else if (st == ST_CWIN) ok = !has_win && has_cw_or_win;
                else if (st == ST_UNK) ok = !has_cw_or_win && !all_cw_or_win && has_non_loss && total_deg > 0;
                else if (st == ST_LOSS) ok = all_win;
                else if (st == ST_BLOSS) ok = !all_win && all_cw_or_win;
                if (!ok) {
                    std::fprintf(stderr, "3v2 VERIFY FAIL %s idx=%llu st=%d (w=%d cw=%d nl=%d aw=%d acw=%d deg=%d)\n",
                                 stem.c_str(), (unsigned long long)i, st, has_win, has_cw_or_win, has_non_loss, all_win, all_cw_or_win, total_deg);
                    std::abort();
                }
            }
            for (int k = 0; k < 6; ++k) counts[k].fetch_add(lc[k], std::memory_order_relaxed);
        });
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        uint64_t cw = counts[ST_WIN], ccw = counts[ST_CWIN], cd = counts[ST_UNK], cbl = counts[ST_BLOSS], cl = counts[ST_LOSS];
        bool has_5cls = (ccw > 0 || cbl > 0);
        uint64_t leg = legal_cnt.load();
        std::printf("[5pc 3v2] %s VERIFIED OK (solve=%.2fs [p1=%d p2=%d] verify=%.2fs | W=%llu CW=%llu D=%llu BL=%llu L=%llu)\n",
                    stem.c_str(), solve_s, p1_last_k, p2_last_k, ver_s,
                    (unsigned long long)cw, (unsigned long long)ccw, (unsigned long long)cd, (unsigned long long)cbl, (unsigned long long)cl);
        std::fflush(stdout);

        // Free 4pc deps before compression (keeps RAM low!)
        dep3v1_ab = DepTable4{};
        dep2v2_bc = DepTable4{};
        dep2v2_ac_ptr.reset();
        dep2v2_qc = DepTable4{};

        uint32_t flags = 0;
        if (has_y_sym) flags |= W5_HAS_Y_SYM;
        if (same_ab) flags |= W5_SAME_AB;
        compress_and_save_w5(out_path, flags, pt_a, pt_b, pt_c, wk_n, dims, n_axes, state, leg, has_5cls, threads_n);
    }
};

// =========================================================================
// 4-vs-1 Solver: White (K + A + B + C) vs Black (K), A <= B <= C, not Q+Q
// =========================================================================
struct Solver4v1 {
    PieceType pt_a, pt_b, pt_c;
    bool royal_a, same_ab, same_bc, all_abc, has_y_sym;
    int wk_n, n_axes;
    int dims[6]{};
    uint64_t half_n5 = 0, n5 = 0;

    explicit Solver4v1(PieceType a, PieceType b, PieceType c) : pt_a(a), pt_b(b), pt_c(c) {
        royal_a = (a == PT_Q);
        has_y_sym = !royal_a;
        wk_n = has_y_sym ? 25 : 50;
        all_abc = (a == b && b == c);
        same_ab = (a == b && b < c);
        same_bc = (a < b && b == c);
        if (all_abc) {
            n_axes = 4; dims[0] = 2; dims[1] = wk_n; dims[2] = TRIPLE90_N; dims[3] = S;
            half_n5 = uint64_t(wk_n) * TRIPLE90_N * S;
        } else if (same_ab) {
            n_axes = 5; dims[0] = 2; dims[1] = wk_n; dims[2] = PAIR90_N; dims[3] = S; dims[4] = S;
            half_n5 = uint64_t(wk_n) * PAIR90_N * S * S;
        } else if (same_bc) {
            n_axes = 5; dims[0] = 2; dims[1] = wk_n; dims[2] = S; dims[3] = PAIR90_N; dims[4] = S;
            half_n5 = uint64_t(wk_n) * S * PAIR90_N * S;
        } else {
            n_axes = 6; dims[0] = 2; dims[1] = wk_n; dims[2] = S; dims[3] = S; dims[4] = S; dims[5] = S;
            half_n5 = uint64_t(wk_n) * S * S * S * S;
        }
        n5 = 2ULL * half_n5;
    }

    inline uint64_t encode(int wk, int p1, int p2, int p3, int bk, int turn) const {
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; p3 = FLIP_X[p3]; bk = FLIP_X[bk]; }
        if (has_y_sym && (wk / COLS) >= HALF_ROWS) { wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; p3 = FLIP_Y[p3]; bk = FLIP_Y[bk]; }
        int wk_id = has_y_sym ? QUAD_ID[wk] : HALF_ID[wk];
        uint64_t local = 0;
        if (all_abc) local = (uint64_t(wk_id) * TRIPLE90_N + triple90_idx(p1, p2, p3)) * S + bk;
        else if (same_ab) local = (((uint64_t(wk_id) * PAIR90_N + PAIR90_IDX[p1][p2]) * S + p3) * S) + bk;
        else if (same_bc) local = (((uint64_t(wk_id) * S + p1) * PAIR90_N + PAIR90_IDX[p2][p3]) * S) + bk;
        else local = ((((uint64_t(wk_id) * S + p1) * S + p2) * S + p3) * S) + bk;
        return uint64_t(turn) * half_n5 + local;
    }

    inline void decode(uint64_t idx, int& wk, int& p1, int& p2, int& p3, int& bk, int& turn) const {
        turn = (idx >= half_n5) ? 1 : 0;
        uint64_t l = idx - uint64_t(turn) * half_n5;
        bk = static_cast<int>(l % S); l /= S;
        if (all_abc) {
            int tid = static_cast<int>(l % TRIPLE90_N); l /= TRIPLE90_N;
            p1 = TRIPLE90_A[tid]; p2 = TRIPLE90_B[tid]; p3 = TRIPLE90_C[tid];
        } else if (same_ab) {
            p3 = static_cast<int>(l % S); l /= S;
            int pc = static_cast<int>(l % PAIR90_N); l /= PAIR90_N;
            p1 = PAIR90_A[pc]; p2 = PAIR90_B[pc];
        } else if (same_bc) {
            int pc = static_cast<int>(l % PAIR90_N); l /= PAIR90_N;
            p2 = PAIR90_A[pc]; p3 = PAIR90_B[pc];
            p1 = static_cast<int>(l % S); l /= S;
        } else {
            p3 = static_cast<int>(l % S); l /= S;
            p2 = static_cast<int>(l % S); l /= S;
            p1 = static_cast<int>(l % S); l /= S;
        }
        wk = has_y_sym ? QUAD_SQ[l] : HALF_SQ[l];
    }

    inline bool w_k_pow(int wk, int p1) const { return royal_a && !on_rank0(wk) && on_rank0(p1); }
    inline bool w_q_pow(int wk, int p1) const { return royal_a && !on_rank0(p1) && on_rank0(wk); }

    inline bool black_in_check(int wk, int p1, int p2, int p3, int bk) const {
        if (royal_a) {
            return piece_attacks(PT_K, wk, bk, w_k_pow(wk, p1), p1, p2, p3) ||
                   piece_attacks(PT_Q, p1, bk, w_q_pow(wk, p1), wk, p2, p3) ||
                   piece_attacks(pt_b, p2, bk, false, wk, p1, p3) ||
                   piece_attacks(pt_c, p3, bk, false, wk, p1, p2);
        }
        return K_ADJ[wk][bk] ||
               piece_attacks(pt_a, p1, bk, false, wk, p2, p3) ||
               piece_attacks(pt_b, p2, bk, false, wk, p1, p3) ||
               piece_attacks(pt_c, p3, bk, false, wk, p1, p2);
    }

    void solve_and_save(const fs::path& tb4_dir, const fs::path& out_path, int threads_n) {
        auto t0 = std::chrono::steady_clock::now();
        std::string stem = std::string("K") + pt_char(pt_a) + pt_char(pt_b) + pt_char(pt_c) + "_K";
        std::printf("[5pc 4v1] Loading 4pc deps for %s (%llu states)...\n", stem.c_str(), (unsigned long long)n5);
        std::fflush(stdout);

        DepTable4 dep_bc, dep_ac, dep_ab;
        dep_bc.load(tb4_dir, true, pt_b, pt_c);
        const DepTable4* p_ac = &dep_bc;
        const DepTable4* p_ab = &dep_bc;
        if (!all_abc) {
            if (pt_a != pt_b) { dep_ac.load(tb4_dir, true, pt_a, pt_c); p_ac = &dep_ac; }
            if (pt_b != pt_c) { dep_ab.load(tb4_dir, true, pt_a, pt_b); p_ab = &dep_ab; }
            else p_ab = p_ac;
        }

        auto eval_captures = [&](int wk, int p1, int p2, int p3, int bk, int turn, auto&& on_cap) {
            if (turn == WHITE) return;
            bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
            for (int k = 0; k < K_NEI[bk].n; ++k) {
                int nbk = K_NEI[bk].sq[k];
                if (!royal_a && K_ADJ[wk][nbk]) continue;
                if (nbk == p1) {
                    bool ok = royal_a ? (!K_ADJ[wk][nbk] && !piece_attacks(pt_b, p2, nbk, false, wk, p3) && !piece_attacks(pt_c, p3, nbk, false, wk, p2))
                                      : (!piece_attacks(pt_b, p2, nbk, false, wk, p3) && !piece_attacks(pt_c, p3, nbk, false, wk, p2));
                    if (ok) on_cap(dep_bc.lookup_3v1(wk, p2, p3, nbk, WHITE));
                } else if (nbk == p2) {
                    bool ok = !(piece_attacks(PT_K, wk, nbk, wkp, p1, p3) ||
                                piece_attacks(pt_a, p1, nbk, wqp, wk, p3) ||
                                piece_attacks(pt_c, p3, nbk, false, wk, p1));
                    if (ok) on_cap(p_ac->lookup_3v1(wk, p1, p3, nbk, WHITE));
                } else if (nbk == p3) {
                    bool ok = !(piece_attacks(PT_K, wk, nbk, wkp, p1, p2) ||
                                piece_attacks(pt_a, p1, nbk, wqp, wk, p2) ||
                                piece_attacks(pt_b, p2, nbk, false, wk, p1));
                    if (ok) on_cap(p_ab->lookup_3v1(wk, p1, p2, nbk, WHITE));
                } else if (royal_a && nbk == wk) {
                    bool ok = !(K_ADJ[p1][nbk] || piece_attacks(pt_b, p2, nbk, false, p1, p3) || piece_attacks(pt_c, p3, nbk, false, p1, p2));
                    if (ok) on_cap(dep_bc.lookup_3v1(p1, p2, p3, nbk, WHITE));
                }
            }
        };

        std::vector<uint8_t> state(n5, ST_INV);
        uint64_t num_chunks = (n5 + CHUNK_SZ - 1) / CHUNK_SZ;
        std::vector<std::atomic<uint8_t>> chunk_active(num_chunks);
        for (uint64_t c = 0; c < num_chunks; ++c) chunk_active[c].store(0, std::memory_order_relaxed);
        std::atomic<uint64_t> legal_cnt{0};

        parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
            uint8_t mv[32];
            uint64_t loc_legal = 0;
            uint8_t c_act = 0;
            for (uint64_t idx = c0; idx < c1; ++idx) {
                int wk, p1, p2, p3, bk, turn;
                decode(idx, wk, p1, p2, p3, bk, turn);
                if (wk == p1 || wk == p2 || wk == p3 || wk == bk ||
                    p1 == p2 || p1 == p3 || p1 == bk ||
                    p2 == p3 || p2 == bk || p3 == bk) continue;
                if (!royal_a && K_ADJ[wk][bk]) continue;
                if (turn == WHITE && black_in_check(wk, p1, p2, p3, bk)) continue;
                ++loc_legal;

                bool has_win_cap = false, has_no_loss_p1 = false, has_loss_cap = false;
                eval_captures(wk, p1, p2, p3, bk, turn, [&](uint8_t ov) {
                    if (ov == W4_LOSS) has_win_cap = true;
                    if (ov != W4_WIN) has_no_loss_p1 = true;
                    if (ov == W4_WIN) has_loss_cap = true;
                });
                if (has_win_cap) { state[idx] = ST_UNK | F_NEXT; c_act |= CF_NEXT; continue; }
                if (has_no_loss_p1) { state[idx] = ST_UNK | F_NO_LOSS; continue; }

                bool has_quiet = false;
                int cnt = 0;
                if (turn == WHITE) {
                    bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                    gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, p3, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (royal_a || !K_ADJ[mv[k]][bk]) { has_quiet = true; break; }
                    if (!has_quiet) { gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, p3, bk, mv, cnt); if (cnt > 0) has_quiet = true; }
                    if (!has_quiet) { gen_quiet_nonpawn(pt_b, p2, false, wk, p1, p3, bk, mv, cnt); if (cnt > 0) has_quiet = true; }
                    if (!has_quiet) { gen_quiet_nonpawn(pt_c, p3, false, wk, p1, p2, bk, mv, cnt); if (cnt > 0) has_quiet = true; }
                } else {
                    for (int k = 0; k < K_NEI[bk].n; ++k) {
                        int nbk = K_NEI[bk].sq[k];
                        if (nbk == wk || nbk == p1 || nbk == p2 || nbk == p3) continue;
                        if (!black_in_check(wk, p1, p2, p3, nbk)) { has_quiet = true; break; }
                    }
                }
                if (!has_quiet) {
                    if (has_loss_cap) { state[idx] = ST_UNK | F_CAND; c_act |= CF_CAND; }
                    else { state[idx] = ST_LOSS | F_FRONTIER; c_act |= CF_FRONT; }
                } else {
                    state[idx] = ST_UNK;
                }
            }
            legal_cnt.fetch_add(loc_legal, std::memory_order_relaxed);
            if (c_act) chunk_active[cid].store(c_act, std::memory_order_relaxed);
        });

        auto emit_quiet_preds = [&](int wk, int p1, int p2, int p3, int bk, int turn, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            if (turn == BLACK) {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                auto emit_wk_in = [&](int cur_wk, int cur_p1, int cur_p2, int cur_p3, int cur_bk) {
                    bool kp = w_k_pow(cur_wk, cur_p1);
                    gen_quiet_nonpawn(PT_K, cur_wk, kp, cur_p1, cur_p2, cur_p3, cur_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (has_y_sym && (old_wk / COLS) >= HALF_ROWS) continue;
                        if (kp && on_rank0(old_wk) && !K_ADJ[cur_wk][old_wk]) continue;
                        fn(encode(old_wk, cur_p1, cur_p2, cur_p3, cur_bk, WHITE));
                    }
                    if (royal_a && on_rank0(cur_wk) && on_rank0(cur_p1)) {
                        gen_quiet_nonpawn(PT_K, cur_wk, true, cur_p1, cur_p2, cur_p3, cur_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[cur_wk][old_wk]) fn(encode(old_wk, cur_p1, cur_p2, cur_p3, cur_bk, WHITE));
                        }
                    }
                };
                emit_wk_in(wk, p1, p2, p3, bk);
                if (royal_a ? ((wk % COLS) <= 3) : ((wk % COLS) == 3)) emit_wk_in(FLIP_X[wk], FLIP_X[p1], FLIP_X[p2], FLIP_X[p3], FLIP_X[bk]);
                if (has_y_sym) {
                    if ((wk / COLS) == 4) emit_wk_in(FLIP_Y[wk], FLIP_Y[p1], FLIP_Y[p2], FLIP_Y[p3], FLIP_Y[bk]);
                    if ((wk % COLS) == 3 && (wk / COLS) == 4)
                        emit_wk_in(FLIP_Y[FLIP_X[wk]], FLIP_Y[FLIP_X[p1]], FLIP_Y[FLIP_X[p2]], FLIP_Y[FLIP_X[p3]], FLIP_Y[FLIP_X[bk]]);
                }
                gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, p3, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_p1 = mv2[k];
                    if (wqp && on_rank0(old_p1) && !K_ADJ[p1][old_p1]) continue;
                    fn(encode(wk, old_p1, p2, p3, bk, WHITE));
                }
                if (royal_a && on_rank0(p1) && on_rank0(wk)) {
                    gen_quiet_nonpawn(PT_Q, p1, true, wk, p2, p3, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_p1 = mv2[k];
                        if (!on_rank0(old_p1) && !K_ADJ[p1][old_p1]) fn(encode(wk, old_p1, p2, p3, bk, WHITE));
                    }
                }
                gen_quiet_nonpawn(pt_b, p2, false, wk, p1, p3, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(encode(wk, p1, mv2[k], p3, bk, WHITE));
                gen_quiet_nonpawn(pt_c, p3, false, wk, p1, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(encode(wk, p1, p2, mv2[k], bk, WHITE));
            } else {
                for (int k = 0; k < K_NEI[bk].n; ++k) {
                    int obk = K_NEI[bk].sq[k];
                    if (obk == wk || obk == p1 || obk == p2 || obk == p3) continue;
                    fn(encode(wk, p1, p2, p3, obk, BLACK));
                }
            }
        };

        // 4v1 never exceeds 90 plies in MMChess (3pc & 3v1 max DTZ <= 69), still support Phase 2 cleanly just in case
        auto run_passes = [&](int start_k, int max_k, uint8_t win_st, uint8_t loss_st, uint8_t req_mask, bool check_k1) -> int {
            int last_k = start_k - 1;
            for (int k = start_k; k <= max_k; ++k) {
                parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    if (!(chunk_active[cid].load(std::memory_order_relaxed) & CF_FRONT)) return;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if (!(s & F_FRONTIER)) continue;
                        uint8_t st = s & ST_MASK;
                        int wk, p1, p2, p3, bk, turn;
                        decode(idx, wk, p1, p2, p3, bk, turn);
                        if (st == ST_LOSS || st == ST_BLOSS) {
                            emit_quiet_preds(wk, p1, p2, p3, bk, turn, [&](uint64_t pre) {
                                uint8_t ps = state[pre];
                                if ((ps & ST_MASK) == ST_UNK && !(ps & F_NEXT)) {
                                    atomic_or_u8(state, pre, F_NEXT);
                                    uint64_t pcid = pre / CHUNK_SZ;
                                    if (!(chunk_active[pcid].load(std::memory_order_relaxed) & CF_NEXT))
                                        chunk_active[pcid].fetch_or(CF_NEXT, std::memory_order_relaxed);
                                }
                            });
                        } else if (st == ST_WIN || st == ST_CWIN) {
                            emit_quiet_preds(wk, p1, p2, p3, bk, turn, [&](uint64_t pre) {
                                uint8_t ps = state[pre];
                                if ((ps & ST_MASK) == ST_UNK && !(ps & F_NO_LOSS) && !(ps & F_CAND)) {
                                    atomic_or_u8(state, pre, F_CAND);
                                    uint64_t pcid = pre / CHUNK_SZ;
                                    if (!(chunk_active[pcid].load(std::memory_order_relaxed) & CF_CAND))
                                        chunk_active[pcid].fetch_or(CF_CAND, std::memory_order_relaxed);
                                }
                            });
                        }
                    }
                });
                std::atomic<uint64_t> step_changes{0};
                parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    uint8_t cf = chunk_active[cid].load(std::memory_order_relaxed);
                    if (!(cf & (CF_FRONT | CF_CAND))) return;
                    uint8_t mv[32];
                    uint64_t ch = 0;
                    bool clear_front = (cf & CF_FRONT) != 0;
                    bool check_cand = (cf & CF_CAND) != 0;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if (clear_front && (s & F_FRONTIER)) { s &= ~F_FRONTIER; state[idx] = s; }
                        if (check_cand && (s & ST_MASK) == ST_UNK && (s & F_CAND)) {
                            int wk, p1, p2, p3, bk, turn;
                            decode(idx, wk, p1, p2, p3, bk, turn);
                            bool all_win = true;
                            int cnt = 0;
                            if (turn == WHITE) {
                                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, p3, bk, mv, cnt);
                                for (int i = 0; i < cnt && all_win; ++i) {
                                    if (royal_a || !K_ADJ[mv[i]][bk]) {
                                        if (!(req_mask & (1u << (state[encode(mv[i], p1, p2, p3, bk, BLACK)] & ST_MASK)))) all_win = false;
                                    }
                                }
                                if (all_win) {
                                    gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, p3, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i)
                                        if (!(req_mask & (1u << (state[encode(wk, mv[i], p2, p3, bk, BLACK)] & ST_MASK)))) all_win = false;
                                }
                                if (all_win) {
                                    gen_quiet_nonpawn(pt_b, p2, false, wk, p1, p3, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i)
                                        if (!(req_mask & (1u << (state[encode(wk, p1, mv[i], p3, bk, BLACK)] & ST_MASK)))) all_win = false;
                                }
                                if (all_win) {
                                    gen_quiet_nonpawn(pt_c, p3, false, wk, p1, p2, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i)
                                        if (!(req_mask & (1u << (state[encode(wk, p1, p2, mv[i], bk, BLACK)] & ST_MASK)))) all_win = false;
                                }
                            } else {
                                for (int i = 0; i < K_NEI[bk].n && all_win; ++i) {
                                    int nbk = K_NEI[bk].sq[i];
                                    if (nbk == wk || nbk == p1 || nbk == p2 || nbk == p3) continue;
                                    if (!black_in_check(wk, p1, p2, p3, nbk)) {
                                        if (!(req_mask & (1u << (state[encode(wk, p1, p2, p3, nbk, WHITE)] & ST_MASK)))) all_win = false;
                                    }
                                }
                            }
                            if (all_win) { state[idx] = loss_st | F_FRONTIER; ++ch; }
                            else state[idx] &= ~F_CAND;
                        }
                    }
                    uint8_t next_cf = (cf & CF_NEXT) | (ch ? CF_FRONT : 0);
                    chunk_active[cid].store(next_cf, std::memory_order_relaxed);
                    if (ch) step_changes.fetch_add(ch, std::memory_order_relaxed);
                });
                parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    uint8_t cf = chunk_active[cid].load(std::memory_order_relaxed);
                    if (!(cf & CF_NEXT)) return;
                    uint64_t ch = 0;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if ((s & ST_MASK) == ST_UNK && (s & F_NEXT)) {
                            state[idx] = win_st | F_FRONTIER;
                            ++ch;
                        }
                    }
                    uint8_t next_cf = (cf & ~CF_NEXT) | (ch ? CF_FRONT : 0);
                    chunk_active[cid].store(next_cf, std::memory_order_relaxed);
                    if (ch) step_changes.fetch_add(ch, std::memory_order_relaxed);
                });
                if (step_changes.load() == 0 && (!check_k1 || k > 1)) break;
                last_k = k;
            }
            return last_k;
        };

        int p1_last = run_passes(1, 150, ST_WIN, ST_LOSS, (1u << ST_WIN), true);
        if (p1_last == 150) {
            parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t cid) {
                uint8_t add_cf = 0;
                for (uint64_t idx = c0; idx < c1; ++idx) {
                    uint8_t s = state[idx];
                    if ((s & ST_MASK) != ST_UNK) {
                        if (s & F_FRONTIER) state[idx] = s | F_DTZ150;
                        continue;
                    }
                    int wk, p1, p2, p3, bk, turn;
                    decode(idx, wk, p1, p2, p3, bk, turn);
                    bool draw_cap = false;
                    eval_captures(wk, p1, p2, p3, bk, turn, [&](uint8_t ov) { if (ov == W4_DRAW) draw_cap = true; });
                    state[idx] = ST_UNK | (draw_cap ? F_NO_LOSS : F_CAND);
                    if (!draw_cap) add_cf |= CF_CAND;
                }
                if (add_cf) chunk_active[cid].fetch_or(add_cf, std::memory_order_relaxed);
            });
            run_passes(151, 2000, ST_CWIN, ST_BLOSS, (1u << ST_WIN) | (1u << ST_CWIN), false);
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();

        std::atomic<uint64_t> counts[6]{};
        parallel_chunks(n5, threads_n, [&](uint64_t c0, uint64_t c1, uint64_t) {
            uint8_t mv[32]; uint64_t lc[6]{};
            for (uint64_t i = c0; i < c1; ++i) {
                uint8_t st = state[i] & ST_MASK;
                ++lc[st];
                if (st == ST_INV) continue;
                int wk, p1, p2, p3, bk, turn;
                decode(i, wk, p1, p2, p3, bk, turn);
                bool hw = false, hcw = false, hnl = false, aw = true, acw = true;
                int tdeg = 0;
                auto cc = [&](uint8_t ov) {
                    ++tdeg;
                    if (ov == W4_LOSS) { hw = true; hcw = true; hnl = true; aw = false; acw = false; }
                    else if (ov == W4_BLOSS) { hcw = true; hnl = true; aw = false; acw = false; }
                    else if (ov == W4_DRAW) { hnl = true; aw = false; acw = false; }
                    else if (ov == W4_CWIN) { aw = false; }
                };
                auto cq = [&](uint8_t raw) {
                    uint8_t cst = raw & ST_MASK;
                    bool dtz150 = (raw & F_DTZ150) != 0;
                    ++tdeg;
                    if (cst == ST_LOSS) { if (!dtz150) hw = true; hcw = true; hnl = true; aw = false; acw = false; }
                    else if (cst == ST_BLOSS) { hcw = true; hnl = true; aw = false; acw = false; }
                    else if (cst == ST_UNK) { hnl = true; aw = false; acw = false; }
                    else if (cst == ST_CWIN) { aw = false; }
                    else if (cst == ST_WIN) { if (dtz150) aw = false; }
                    else std::abort();
                };
                eval_captures(wk, p1, p2, p3, bk, turn, cc);
                int cnt = 0;
                if (turn == WHITE) {
                    bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                    gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, p3, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) if (royal_a || !K_ADJ[mv[k]][bk]) cq(state[encode(mv[k], p1, p2, p3, bk, BLACK)]);
                    gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, p3, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) cq(state[encode(wk, mv[k], p2, p3, bk, BLACK)]);
                    gen_quiet_nonpawn(pt_b, p2, false, wk, p1, p3, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) cq(state[encode(wk, p1, mv[k], p3, bk, BLACK)]);
                    gen_quiet_nonpawn(pt_c, p3, false, wk, p1, p2, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) cq(state[encode(wk, p1, p2, mv[k], bk, BLACK)]);
                } else {
                    for (int k = 0; k < K_NEI[bk].n; ++k) {
                        int nbk = K_NEI[bk].sq[k];
                        if (nbk == wk || nbk == p1 || nbk == p2 || nbk == p3) continue;
                        if (!black_in_check(wk, p1, p2, p3, nbk)) cq(state[encode(wk, p1, p2, p3, nbk, WHITE)]);
                    }
                }
                bool ok = (st == ST_WIN) ? hw : (st == ST_CWIN ? (!hw && hcw) : (st == ST_UNK ? (!hcw && !acw && hnl && tdeg > 0) : (st == ST_LOSS ? aw : (!aw && acw))));
                if (!ok) { std::fprintf(stderr, "4v1 VERIFY FAIL %s idx=%llu\n", stem.c_str(), (unsigned long long)i); std::abort(); }
            }
            for (int k = 0; k < 6; ++k) counts[k].fetch_add(lc[k], std::memory_order_relaxed);
        });
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();
        uint64_t cw = counts[ST_WIN], ccw = counts[ST_CWIN], cd = counts[ST_UNK], cbl = counts[ST_BLOSS], cl = counts[ST_LOSS];
        std::printf("[5pc 4v1] %s VERIFIED OK (solve=%.2fs [p1=%d] verify=%.2fs | W=%llu CW=%llu D=%llu BL=%llu L=%llu)\n",
                    stem.c_str(), solve_s, p1_last, ver_s,
                    (unsigned long long)cw, (unsigned long long)ccw, (unsigned long long)cd, (unsigned long long)cbl, (unsigned long long)cl);
        std::fflush(stdout);

        dep_bc = DepTable4{}; dep_ac = DepTable4{}; dep_ab = DepTable4{};
        uint32_t flags = W5_IS_4V1;
        if (has_y_sym) flags |= W5_HAS_Y_SYM;
        if (same_ab) flags |= W5_SAME_AB;
        if (same_bc) flags |= W5_SAME_BC;
        if (all_abc) flags |= W5_ALL_ABC;
        compress_and_save_w5(out_path, flags, pt_a, pt_b, pt_c, wk_n, dims, n_axes, state, legal_cnt.load(), (ccw > 0 || cbl > 0), threads_n);
    }
};

// =========================================================================
// 3-vs-2 Pawn Solver: White (K + A + B) vs Black (K + C), at least one P
// Solved bottom-up via progress-ordered rank-tuple slices + DepTable5.
// =========================================================================
struct Solver3v2Pawn {
    enum LayoutMode { LM_KXP_KY = 0, LM_KXY_KP = 1, LM_KPP_KY = 2, LM_KXP_KP = 3, LM_KPP_KP = 4 };

    PieceType pt_a, pt_b, pt_c;
    bool royal_a, royal_c, same_ab, has_wp1, has_wp2, has_bp;
    LayoutMode lmode;
    int wk_n = 50, n_axes = 0;
    int dims[6]{};
    uint64_t solve_strides[6]{};
    uint64_t n5 = 0, inner_n = 0, half_inner = 0, num_cfgs = 0;

    explicit Solver3v2Pawn(PieceType a, PieceType b, PieceType c) : pt_a(a), pt_b(b), pt_c(c) {
        royal_a = (a == PT_Q);
        royal_c = (c == PT_Q);
        same_ab = (a == b);
        has_wp1 = (a == PT_P);
        has_wp2 = (b == PT_P);
        has_bp  = (c == PT_P);
        wk_n = 50;

        if (!has_wp1 && has_wp2 && !has_bp)      lmode = LM_KXP_KY;
        else if (!has_wp2 && !has_bp)            { std::abort(); }
        else if (!has_wp1 && !has_wp2 && has_bp) lmode = LM_KXY_KP;
        else if (has_wp1 && has_wp2 && !has_bp)  lmode = LM_KPP_KY;
        else if (!has_wp1 && has_wp2 && has_bp)  lmode = LM_KXP_KP;
        else                                     lmode = LM_KPP_KP;

        if (same_ab) {
            n_axes = 5;
            dims[0] = 2; dims[1] = wk_n;
            dims[2] = has_wp1 ? PAIR72_N : PAIR90_N;
            dims[3] = has_bp ? PAWN_N : S;
            dims[4] = S;
        } else {
            n_axes = 6;
            dims[0] = 2; dims[1] = wk_n;
            dims[2] = has_wp1 ? PAWN_N : S;
            dims[3] = has_wp2 ? PAWN_N : S;
            dims[4] = has_bp ? PAWN_N : S;
            dims[5] = S;
        }

        if (lmode == LM_KXP_KY) {
            num_cfgs = PAWN_N;
            inner_n = uint64_t(2) * wk_n * S * S * S; // turn, wk, p1, cs, bk
            solve_strides[5] = 1; solve_strides[4] = S; solve_strides[2] = uint64_t(S) * S;
            solve_strides[1] = uint64_t(S) * S * S; solve_strides[0] = uint64_t(wk_n) * S * S * S;
            solve_strides[3] = inner_n;
        } else if (lmode == LM_KXY_KP) {
            num_cfgs = PAWN_N;
            if (same_ab) {
                inner_n = uint64_t(2) * wk_n * PAIR90_N * S; // turn, wk, pair90, bk
                solve_strides[4] = 1; solve_strides[2] = S;
                solve_strides[1] = uint64_t(PAIR90_N) * S;
                solve_strides[0] = uint64_t(wk_n) * PAIR90_N * S;
                solve_strides[3] = inner_n;
            } else {
                inner_n = uint64_t(2) * wk_n * S * S * S; // turn, wk, p1, p2, bk
                solve_strides[5] = 1; solve_strides[3] = S; solve_strides[2] = uint64_t(S) * S;
                solve_strides[1] = uint64_t(S) * S * S;
                solve_strides[0] = uint64_t(wk_n) * S * S * S;
                solve_strides[4] = inner_n;
            }
        } else if (lmode == LM_KPP_KY) {
            num_cfgs = PAIR72_N;
            inner_n = uint64_t(2) * wk_n * S * S; // turn, wk, cs, bk
            solve_strides[4] = 1; solve_strides[3] = S;
            solve_strides[1] = uint64_t(S) * S;
            solve_strides[0] = uint64_t(wk_n) * S * S;
            solve_strides[2] = inner_n;
        } else if (lmode == LM_KXP_KP) {
            num_cfgs = uint64_t(PAWN_N) * PAWN_N;
            inner_n = uint64_t(2) * wk_n * S * S; // turn, wk, p1, bk
            solve_strides[5] = 1; solve_strides[2] = S;
            solve_strides[1] = uint64_t(S) * S;
            solve_strides[0] = uint64_t(wk_n) * S * S;
            solve_strides[4] = inner_n;
            solve_strides[3] = uint64_t(PAWN_N) * inner_n;
        } else { // LM_KPP_KP
            num_cfgs = uint64_t(PAIR72_N) * PAWN_N;
            inner_n = uint64_t(2) * wk_n * S; // turn, wk, bk
            solve_strides[4] = 1;
            solve_strides[1] = S;
            solve_strides[0] = uint64_t(wk_n) * S;
            solve_strides[3] = inner_n;
            solve_strides[2] = uint64_t(PAWN_N) * inner_n;
        }
        half_inner = inner_n / 2;
        n5 = num_cfgs * inner_n;
    }

    inline uint64_t encode(int wk, int p1, int p2, int cs, int bk, int turn) const {
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; cs = FLIP_X[cs]; bk = FLIP_X[bk]; }
        int wk_id = HALF_ID[wk];
        uint64_t cfg = 0, in = 0;
        if (lmode == LM_KXP_KY) {
            cfg = static_cast<uint64_t>(p2 - WP_MIN);
            in = (((uint64_t(wk_id) * S + p1) * S + cs) * S) + bk;
        } else if (lmode == LM_KXY_KP) {
            cfg = static_cast<uint64_t>(cs);
            if (same_ab) in = ((uint64_t(wk_id) * PAIR90_N + PAIR90_IDX[p1][p2]) * S) + bk;
            else         in = (((uint64_t(wk_id) * S + p1) * S + p2) * S) + bk;
        } else if (lmode == LM_KPP_KY) {
            cfg = static_cast<uint64_t>(PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN]);
            in = ((uint64_t(wk_id) * S + cs) * S) + bk;
        } else if (lmode == LM_KXP_KP) {
            cfg = uint64_t(p2 - WP_MIN) * PAWN_N + cs;
            in = ((uint64_t(wk_id) * S + p1) * S) + bk;
        } else {
            cfg = uint64_t(PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN]) * PAWN_N + cs;
            in = uint64_t(wk_id) * S + bk;
        }
        return cfg * inner_n + uint64_t(turn) * half_inner + in;
    }

    inline void decode(uint64_t idx, int& wk, int& p1, int& p2, int& cs, int& bk, int& turn) const {
        uint64_t cfg = idx / inner_n;
        uint64_t l = idx - cfg * inner_n;
        turn = (l >= half_inner) ? 1 : 0;
        if (turn) l -= half_inner;
        bk = static_cast<int>(l % S); l /= S;

        if (lmode == LM_KXP_KY) {
            cs = static_cast<int>(l % S); l /= S;
            p1 = static_cast<int>(l % S); l /= S;
            wk = HALF_SQ[l];
            p2 = static_cast<int>(cfg) + WP_MIN;
        } else if (lmode == LM_KXY_KP) {
            cs = static_cast<int>(cfg);
            if (same_ab) {
                int pc = static_cast<int>(l % PAIR90_N); l /= PAIR90_N;
                p1 = PAIR90_A[pc]; p2 = PAIR90_B[pc];
            } else {
                p2 = static_cast<int>(l % S); l /= S;
                p1 = static_cast<int>(l % S); l /= S;
            }
            wk = HALF_SQ[l];
        } else if (lmode == LM_KPP_KY) {
            cs = static_cast<int>(l % S); l /= S;
            wk = HALF_SQ[l];
            int pc = static_cast<int>(cfg);
            p1 = PAIR72_A[pc] + WP_MIN; p2 = PAIR72_B[pc] + WP_MIN;
        } else if (lmode == LM_KXP_KP) {
            p1 = static_cast<int>(l % S); l /= S;
            wk = HALF_SQ[l];
            cs = static_cast<int>(cfg % PAWN_N);
            p2 = static_cast<int>(cfg / PAWN_N) + WP_MIN;
        } else {
            wk = HALF_SQ[l];
            cs = static_cast<int>(cfg % PAWN_N);
            int pc = static_cast<int>(cfg / PAWN_N);
            p1 = PAIR72_A[pc] + WP_MIN; p2 = PAIR72_B[pc] + WP_MIN;
        }
    }

    inline int cfg_prog(uint64_t cfg) const {
        if (lmode == LM_KXP_KY) {
            return (int(cfg) + WP_MIN) / COLS - 2;
        } else if (lmode == LM_KXY_KP) {
            return 7 - (int(cfg) / COLS);
        } else if (lmode == LM_KPP_KY) {
            int p1 = PAIR72_A[cfg] + WP_MIN, p2 = PAIR72_B[cfg] + WP_MIN;
            return (p1 / COLS - 2) + (p2 / COLS - 2);
        } else if (lmode == LM_KXP_KP) {
            int p2 = int(cfg / PAWN_N) + WP_MIN, cs = int(cfg % PAWN_N);
            return (p2 / COLS - 2) + (7 - cs / COLS);
        } else {
            int pc = int(cfg / PAWN_N), cs = int(cfg % PAWN_N);
            int p1 = PAIR72_A[pc] + WP_MIN, p2 = PAIR72_B[pc] + WP_MIN;
            return (p1 / COLS - 2) + (p2 / COLS - 2) + (7 - cs / COLS);
        }
    }

    inline bool w_k_pow(int wk, int p1) const { return royal_a && !on_rank0(wk) && on_rank0(p1); }
    inline bool w_q_pow(int wk, int p1) const { return royal_a && !on_rank0(p1) && on_rank0(wk); }
    inline bool b_k_pow(int bk, int cs) const { return royal_c && !on_rank9(bk) && on_rank9(cs); }
    inline bool b_q_pow(int bk, int cs) const { return royal_c && !on_rank9(cs) && on_rank9(bk); }

    inline bool black_in_check(int wk, int p1, int p2, int cs, int bk) const {
        if (royal_c) return false;
        if (royal_a) {
            return piece_attacks(PT_K, wk, bk, w_k_pow(wk, p1), p1, p2, cs) ||
                   piece_attacks(PT_Q, p1, bk, w_q_pow(wk, p1), wk, p2, cs) ||
                   piece_attacks_side(pt_b, WHITE, p2, bk, false, wk, p1, cs);
        }
        return K_ADJ[wk][bk] ||
               piece_attacks_side(pt_a, WHITE, p1, bk, false, wk, p2, cs) ||
               piece_attacks_side(pt_b, WHITE, p2, bk, false, wk, p1, cs);
    }

    inline bool white_in_check(int wk, int p1, int p2, int cs, int bk) const {
        if (royal_a) return false;
        if (royal_c) {
            return piece_attacks(PT_K, bk, wk, b_k_pow(bk, cs), cs, p1, p2) ||
                   piece_attacks(PT_Q, cs, wk, b_q_pow(bk, cs), bk, p1, p2);
        }
        return K_ADJ[bk][wk] || piece_attacks_side(pt_c, BLACK, cs, wk, false, bk, p1, p2);
    }

    static inline uint8_t probe_2v2(const DepTable4& tb, PieceType wpt, PieceType bpt, int wk, int wa, int bk, int bb, int turn) {
        if (wpt <= bpt) return tb.lookup_2v2(wk, wa, bk, bb, turn);
        return tb.lookup_2v2(FLIP_Y[bk], FLIP_Y[bb], FLIP_Y[wk], FLIP_Y[wa], 1 - turn);
    }

    static inline uint8_t st_to_w4(uint8_t raw_st) {
        switch (raw_st & ST_MASK) {
            case ST_LOSS:  return W4_LOSS;
            case ST_BLOSS: return W4_BLOSS;
            case ST_UNK:   return W4_DRAW;
            case ST_CWIN:  return W4_CWIN;
            case ST_WIN:   return W4_WIN;
            default: std::abort();
        }
    }

    void solve_and_save(const fs::path& tb_dir, const fs::path& out_path, int threads_n) {
        auto t0 = std::chrono::steady_clock::now();
        std::string stem = std::string("K") + pt_char(pt_a) + pt_char(pt_b) + "_K" + pt_char(pt_c);
        std::printf("[5pc 3v2P] Loading 4pc deps for %s (%llu states, %llu cfgs)...\n",
                    stem.c_str(), (unsigned long long)n5, (unsigned long long)num_cfgs);
        std::fflush(stdout);

        // On-demand 4pc cache keyed by (x <= y)
        std::array<std::array<DepTable4, 9>, 9> dep3v1_cache{};
        std::array<std::array<bool, 9>, 9> dep3v1_ok{};
        auto get_3v1 = [&](PieceType x, PieceType y) -> const DepTable4& {
            if (x > y) std::swap(x, y);
            if (!dep3v1_ok[x][y]) {
                dep3v1_cache[x][y].load(tb_dir, true, x, y);
                dep3v1_ok[x][y] = true;
            }
            return dep3v1_cache[x][y];
        };
        std::array<std::array<DepTable4, 9>, 9> dep2v2_cache{};
        std::array<std::array<bool, 9>, 9> dep2v2_ok{};
        auto get_2v2 = [&](PieceType x, PieceType y) -> const DepTable4& {
            if (x > y) std::swap(x, y);
            if (!dep2v2_ok[x][y]) {
                dep2v2_cache[x][y].load(tb_dir, false, x, y);
                dep2v2_ok[x][y] = true;
            }
            return dep2v2_cache[x][y];
        };

        // Preload base 4pc tables + pawn capture-promotion 4pc tables
        const DepTable4* dep3v1_ab = &get_3v1(pt_a, pt_b);
        const DepTable4* dep2v2_bc = &get_2v2(pt_b, pt_c);
        const DepTable4* dep2v2_ac = same_ab ? dep2v2_bc : &get_2v2(pt_a, pt_c);
        const DepTable4* dep3v1_wprom[9]{};
        if (has_wp2) {
            for (PieceType pp : FINAL_PROM_TYPES) dep3v1_wprom[pp] = &get_3v1(pt_a, pp);
        }
        const DepTable4* dep2v2_bprom_a[9]{};
        const DepTable4* dep2v2_bprom_b[9]{};
        if (has_bp) {
            for (PieceType pp : FINAL_PROM_TYPES) {
                dep2v2_bprom_b[pp] = &get_2v2(pt_b, pp);
                dep2v2_bprom_a[pp] = (pt_a == pt_b) ? dep2v2_bprom_b[pp] : &get_2v2(pt_a, pp);
            }
        }

        // Lazy 5pc promotion target tables (streamed one-turn-only per needed rank window)
        DepTable5 w_prom_tb[9]{}; // need_turn = BLACK (1)
        DepTable5 b_prom_tb[9]{}; // need_turn = WHITE (0)

        std::vector<uint8_t> state(n5, ST_INV);

        // Partition configs into progress slices (max_prog down to 0)
        int max_prog = 0;
        for (uint64_t cfg = 0; cfg < num_cfgs; ++cfg) max_prog = std::max(max_prog, cfg_prog(cfg));
        std::vector<std::vector<uint64_t>> prog_cfgs(max_prog + 1);
        for (uint64_t cfg = 0; cfg < num_cfgs; ++cfg) prog_cfgs[cfg_prog(cfg)].push_back(cfg);

        // Precompute per-slice promotion needs so each DepTable5 is loaded at most once and freed ASAP
        struct PromNeed { bool w_terr = false, w_final = false, b_terr = false, b_final = false; };
        std::vector<PromNeed> s_need(max_prog + 1);
        for (int pr = max_prog; pr >= 0; --pr) {
            for (uint64_t cfg : prog_cfgs[pr]) {
                int r1 = -1, r2 = -1, rb = -1;
                if (lmode == LM_KXP_KY) { r2 = (int(cfg) + WP_MIN) / COLS; }
                else if (lmode == LM_KXY_KP) { rb = int(cfg) / COLS; }
                else if (lmode == LM_KPP_KY) { r1 = (PAIR72_A[cfg] + WP_MIN) / COLS; r2 = (PAIR72_B[cfg] + WP_MIN) / COLS; }
                else if (lmode == LM_KXP_KP) { r2 = int(cfg / PAWN_N + WP_MIN) / COLS; rb = int(cfg % PAWN_N) / COLS; }
                else { int pc = int(cfg / PAWN_N); r1 = (PAIR72_A[pc] + WP_MIN) / COLS; r2 = (PAIR72_B[pc] + WP_MIN) / COLS; rb = int(cfg % PAWN_N) / COLS; }
                if (r1 == 8 || r2 == 8) s_need[pr].w_final = true;
                if ((r1 >= 5 && r1 <= 8) || (r2 >= 5 && r2 <= 8)) s_need[pr].w_terr = true;
                if (rb == 1) s_need[pr].b_final = true;
                if (rb >= 1 && rb <= 4) s_need[pr].b_terr = true;
            }
        }
        std::vector<PromNeed> fut_need(max_prog + 1);
        for (int pr = 0; pr <= max_prog; ++pr) {
            PromNeed acc = s_need[pr];
            if (pr > 0) {
                acc.w_terr  = acc.w_terr  || fut_need[pr - 1].w_terr;
                acc.w_final = acc.w_final || fut_need[pr - 1].w_final;
                acc.b_terr  = acc.b_terr  || fut_need[pr - 1].b_terr;
                acc.b_final = acc.b_final || fut_need[pr - 1].b_final;
            }
            fut_need[pr] = acc;
        }

        // Helper: evaluate ALL zeroing moves (all captures + all pawn pushes & push-promotions)
        auto eval_zeroing = [&](int wk, int p1, int p2, int cs, int bk, int turn, auto&& on_ov) {
            uint8_t land = 0;
            uint8_t pmv[4];
            int pcnt = 0;

            auto probe_w3v1_prom = [&](PieceType pp, int other_sq, int dest, int opp_k) {
                const DepTable4& tb = *dep3v1_wprom[pp];
                if (pt_a <= pp) on_ov(tb.lookup_3v1(wk, other_sq, dest, opp_k, BLACK));
                else            on_ov(tb.lookup_3v1(wk, dest, other_sq, opp_k, BLACK));
            };
            auto probe_w5_prom = [&](PieceType pp, int other_sq, int dest) {
                const DepTable5& tb = w_prom_tb[pp];
                if (pt_a <= pp) on_ov(tb.lookup(wk, other_sq, dest, cs, bk));
                else            on_ov(tb.lookup(wk, dest, other_sq, cs, bk));
            };
            auto do_wpawn_push_and_cap = [&](int psq, int other_sq, bool other_is_q) {
                // Mid-attacked helper when moving pawn is lifted (4 pieces remain: wk, other_sq, cs, bk)
                bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                auto mid_atk = [&](int f1) {
                    return piece_attacks(PT_K, bk, f1, bkp, wk, other_sq, cs) ||
                           piece_attacks_side(pt_c, BLACK, cs, f1, bqp, wk, other_sq, bk);
                };
                gen_pawn_pushes_5(psq, WHITE, wk, other_sq, cs, bk, mid_atk, pmv, pcnt);
                for (int k = 0; k < pcnt; ++k) {
                    int nsq = pmv[k];
                    int np1 = (psq == p1) ? nsq : p1;
                    int np2 = (psq == p2) ? nsq : p2;
                    if (white_in_check(wk, np1, np2, cs, bk)) continue;
                    // Stay P
                    on_ov(st_to_w4(state[encode(wk, np1, np2, cs, bk, BLACK)]));
                    // Optional promotion in White enemy territory
                    if (in_enemy_terr(nsq, WHITE)) {
                        if (on_rank9(nsq)) {
                            for (PieceType pp : FINAL_PROM_TYPES) probe_w5_prom(pp, other_sq, nsq);
                        } else {
                            for (PieceType pp : TERR_PROM_TYPES) probe_w5_prom(pp, other_sq, nsq);
                        }
                    }
                }
                // Diagonal captures
                int px = psq % COLS, py = psq / COLS;
                if (py < ROWS - 1) {
                    for (int dx : {-1, 1}) {
                        int nx = px + dx;
                        if (nx < 0 || nx >= COLS) continue;
                        int csq = (py + 1) * COLS + nx;
                        if (csq == cs) {
                            if (royal_a || !K_ADJ[bk][wk]) {
                                int np1 = (psq == p1) ? csq : p1;
                                int np2 = (psq == p2) ? csq : p2;
                                on_ov(dep3v1_ab->lookup_3v1(wk, np1, np2, bk, BLACK));
                                if (in_enemy_terr(csq, WHITE)) {
                                    if (on_rank9(csq)) {
                                        for (PieceType pp : FINAL_PROM_TYPES) probe_w3v1_prom(pp, other_sq, csq, bk);
                                    } else {
                                        for (PieceType pp : TERR_PROM_TYPES) probe_w3v1_prom(pp, other_sq, csq, bk);
                                    }
                                }
                            }
                        } else if (royal_c && csq == bk) {
                            if (royal_a || !K_ADJ[cs][wk]) {
                                int np1 = (psq == p1) ? csq : p1;
                                int np2 = (psq == p2) ? csq : p2;
                                on_ov(dep3v1_ab->lookup_3v1(wk, np1, np2, cs, BLACK));
                                if (in_enemy_terr(csq, WHITE)) {
                                    if (on_rank9(csq)) {
                                        for (PieceType pp : FINAL_PROM_TYPES) probe_w3v1_prom(pp, other_sq, csq, cs);
                                    } else {
                                        for (PieceType pp : TERR_PROM_TYPES) probe_w3v1_prom(pp, other_sq, csq, cs);
                                    }
                                }
                            }
                        }
                    }
                }
            };

            if (turn == WHITE) {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                if (piece_capture_dest(PT_K, wk, cs, wkp, p1, p2, bk, land)) {
                    if (royal_a || !K_ADJ[bk][land]) on_ov(dep3v1_ab->lookup_3v1(land, p1, p2, bk, BLACK));
                }
                if (!has_wp1) {
                    if (piece_capture_dest(pt_a, p1, cs, wqp, wk, p2, bk, land)) {
                        if (royal_a || !K_ADJ[bk][wk]) on_ov(dep3v1_ab->lookup_3v1(wk, land, p2, bk, BLACK));
                    }
                } else {
                    do_wpawn_push_and_cap(p1, p2, false);
                }
                if (!has_wp2) {
                    if (piece_capture_dest(pt_b, p2, cs, false, wk, p1, bk, land)) {
                        if (royal_a || !K_ADJ[bk][wk]) on_ov(dep3v1_ab->lookup_3v1(wk, p1, land, bk, BLACK));
                    }
                } else {
                    do_wpawn_push_and_cap(p2, p1, royal_a);
                }
                if (royal_c) {
                    if (piece_capture_dest(PT_K, wk, bk, wkp, p1, p2, cs, land)) {
                        if (royal_a || !K_ADJ[cs][land]) on_ov(dep3v1_ab->lookup_3v1(land, p1, p2, cs, BLACK));
                    }
                    if (!has_wp1) {
                        if (piece_capture_dest(pt_a, p1, bk, wqp, wk, p2, cs, land)) {
                            if (royal_a || !K_ADJ[cs][wk]) on_ov(dep3v1_ab->lookup_3v1(wk, land, p2, cs, BLACK));
                        }
                    }
                    if (!has_wp2) {
                        if (piece_capture_dest(pt_b, p2, bk, false, wk, p1, cs, land)) {
                            if (royal_a || !K_ADJ[cs][wk]) on_ov(dep3v1_ab->lookup_3v1(wk, p1, land, cs, BLACK));
                        }
                    }
                }
            } else {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                // BK captures p1, p2, wk
                if (piece_capture_dest(PT_K, bk, p1, bkp, wk, p2, cs, land)) {
                    bool ok = royal_c || !(K_ADJ[wk][land] || piece_attacks_side(pt_b, WHITE, p2, land, false, wk, cs));
                    if (ok) on_ov(probe_2v2(*dep2v2_bc, pt_b, pt_c, wk, p2, land, cs, WHITE));
                }
                if (piece_capture_dest(PT_K, bk, p2, bkp, wk, p1, cs, land)) {
                    bool ok = royal_c || !(piece_attacks(PT_K, wk, land, wkp, p1, cs) ||
                                           piece_attacks_side(pt_a, WHITE, p1, land, wqp, wk, cs));
                    if (ok) on_ov(probe_2v2(*dep2v2_ac, pt_a, pt_c, wk, p1, land, cs, WHITE));
                }
                if (royal_a && piece_capture_dest(PT_K, bk, wk, bkp, p1, p2, cs, land)) {
                    bool ok = royal_c || !(K_ADJ[p1][land] || piece_attacks_side(pt_b, WHITE, p2, land, false, p1, cs));
                    if (ok) on_ov(probe_2v2(*dep2v2_bc, pt_b, pt_c, p1, p2, land, cs, WHITE));
                }

                if (!has_bp) {
                    if (piece_capture_dest(pt_c, cs, p1, bqp, wk, p2, bk, land)) {
                        bool ok = royal_c || !(K_ADJ[wk][bk] || piece_attacks_side(pt_b, WHITE, p2, bk, false, wk, land));
                        if (ok) on_ov(probe_2v2(*dep2v2_bc, pt_b, pt_c, wk, p2, bk, land, WHITE));
                    }
                    if (piece_capture_dest(pt_c, cs, p2, bqp, wk, p1, bk, land)) {
                        bool ok = royal_c || !(piece_attacks(PT_K, wk, bk, wkp, p1, land) ||
                                               piece_attacks_side(pt_a, WHITE, p1, bk, wqp, wk, land));
                        if (ok) on_ov(probe_2v2(*dep2v2_ac, pt_a, pt_c, wk, p1, bk, land, WHITE));
                    }
                    if (royal_a && piece_capture_dest(pt_c, cs, wk, bqp, p1, p2, bk, land)) {
                        bool ok = royal_c || !(K_ADJ[p1][bk] || piece_attacks_side(pt_b, WHITE, p2, bk, false, p1, land));
                        if (ok) on_ov(probe_2v2(*dep2v2_bc, pt_b, pt_c, p1, p2, bk, land, WHITE));
                    }
                } else {
                    // Black Pawn cs pushes & promotions + diagonal captures
                    auto mid_atk_b = [&](int f1) {
                        if (royal_a) {
                            return piece_attacks(PT_K, wk, f1, wkp, p1, p2, bk) ||
                                   piece_attacks(PT_Q, p1, f1, wqp, wk, p2, bk) ||
                                   piece_attacks_side(pt_b, WHITE, p2, f1, false, wk, p1, bk);
                        }
                        return K_ADJ[wk][f1] ||
                               piece_attacks_side(pt_a, WHITE, p1, f1, false, wk, p2, bk) ||
                               piece_attacks_side(pt_b, WHITE, p2, f1, false, wk, p1, bk);
                    };
                    gen_pawn_pushes_5(cs, BLACK, wk, p1, p2, bk, mid_atk_b, pmv, pcnt);
                    for (int k = 0; k < pcnt; ++k) {
                        int ncs = pmv[k];
                        if (black_in_check(wk, p1, p2, ncs, bk)) continue;
                        on_ov(st_to_w4(state[encode(wk, p1, p2, ncs, bk, WHITE)]));
                        if (in_enemy_terr(ncs, BLACK)) {
                            if (on_rank0(ncs)) {
                                for (PieceType pp : FINAL_PROM_TYPES) on_ov(b_prom_tb[pp].lookup(wk, p1, p2, ncs, bk));
                            } else {
                                for (PieceType pp : TERR_PROM_TYPES) on_ov(b_prom_tb[pp].lookup(wk, p1, p2, ncs, bk));
                            }
                        }
                    }
                    int px = cs % COLS, py = cs / COLS;
                    if (py > 0) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py - 1) * COLS + nx;
                            if (csq == p1) {
                                if (!(K_ADJ[wk][bk] || piece_attacks_side(pt_b, WHITE, p2, bk, false, wk, csq))) {
                                    on_ov(probe_2v2(*dep2v2_bc, pt_b, PT_P, wk, p2, bk, csq, WHITE));
                                    if (in_enemy_terr(csq, BLACK)) {
                                        if (on_rank0(csq)) {
                                            for (PieceType pp : FINAL_PROM_TYPES) on_ov(probe_2v2(*dep2v2_bprom_b[pp], pt_b, pp, wk, p2, bk, csq, WHITE));
                                        } else {
                                            for (PieceType pp : TERR_PROM_TYPES) on_ov(probe_2v2(*dep2v2_bprom_b[pp], pt_b, pp, wk, p2, bk, csq, WHITE));
                                        }
                                    }
                                }
                            } else if (csq == p2) {
                                if (!(piece_attacks(PT_K, wk, bk, wkp, p1, csq) || piece_attacks_side(pt_a, WHITE, p1, bk, wqp, wk, csq))) {
                                    on_ov(probe_2v2(*dep2v2_ac, pt_a, PT_P, wk, p1, bk, csq, WHITE));
                                    if (in_enemy_terr(csq, BLACK)) {
                                        if (on_rank0(csq)) {
                                            for (PieceType pp : FINAL_PROM_TYPES) on_ov(probe_2v2(*dep2v2_bprom_a[pp], pt_a, pp, wk, p1, bk, csq, WHITE));
                                        } else {
                                            for (PieceType pp : TERR_PROM_TYPES) on_ov(probe_2v2(*dep2v2_bprom_a[pp], pt_a, pp, wk, p1, bk, csq, WHITE));
                                        }
                                    }
                                }
                            } else if (royal_a && csq == wk) {
                                if (!(K_ADJ[p1][bk] || piece_attacks_side(pt_b, WHITE, p2, bk, false, p1, csq))) {
                                    on_ov(probe_2v2(*dep2v2_bc, pt_b, PT_P, p1, p2, bk, csq, WHITE));
                                    if (in_enemy_terr(csq, BLACK)) {
                                        if (on_rank0(csq)) {
                                            for (PieceType pp : FINAL_PROM_TYPES) on_ov(probe_2v2(*dep2v2_bprom_b[pp], pt_b, pp, p1, p2, bk, csq, WHITE));
                                        } else {
                                            for (PieceType pp : TERR_PROM_TYPES) on_ov(probe_2v2(*dep2v2_bprom_b[pp], pt_b, pp, p1, p2, bk, csq, WHITE));
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        };

        auto emit_quiet_preds = [&](int wk, int p1, int p2, int cs, int bk, int turn, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            if (turn == BLACK) {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                auto emit_wk_in = [&](int cur_wk, int cur_p1, int cur_p2, int cur_cs, int cur_bk) {
                    bool kp = w_k_pow(cur_wk, cur_p1);
                    gen_quiet_nonpawn(PT_K, cur_wk, kp, cur_p1, cur_p2, cur_cs, cur_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (kp && on_rank0(old_wk) && !K_ADJ[cur_wk][old_wk]) continue;
                        fn(encode(old_wk, cur_p1, cur_p2, cur_cs, cur_bk, WHITE));
                    }
                    if (royal_a && on_rank0(cur_wk) && on_rank0(cur_p1)) {
                        gen_quiet_nonpawn(PT_K, cur_wk, true, cur_p1, cur_p2, cur_cs, cur_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[cur_wk][old_wk]) fn(encode(old_wk, cur_p1, cur_p2, cur_cs, cur_bk, WHITE));
                        }
                    }
                };
                emit_wk_in(wk, p1, p2, cs, bk);
                if (royal_a ? ((wk % COLS) <= 3) : ((wk % COLS) == 3)) {
                    emit_wk_in(FLIP_X[wk], FLIP_X[p1], FLIP_X[p2], FLIP_X[cs], FLIP_X[bk]);
                }

                if (!has_wp1) {
                    gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_p1 = mv2[k];
                        if (wqp && on_rank0(old_p1) && !K_ADJ[p1][old_p1]) continue;
                        fn(encode(wk, old_p1, p2, cs, bk, WHITE));
                    }
                    if (royal_a && on_rank0(p1) && on_rank0(wk)) {
                        gen_quiet_nonpawn(PT_Q, p1, true, wk, p2, cs, bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_p1 = mv2[k];
                            if (!on_rank0(old_p1) && !K_ADJ[p1][old_p1]) fn(encode(wk, old_p1, p2, cs, bk, WHITE));
                        }
                    }
                }
                if (!has_wp2) {
                    gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, p1, mv2[k], cs, bk, WHITE));
                }
            } else {
                bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_bk = mv2[k];
                    if (bkp && on_rank9(old_bk) && !K_ADJ[bk][old_bk]) continue;
                    fn(encode(wk, p1, p2, cs, old_bk, BLACK));
                }
                if (royal_c && on_rank9(bk) && on_rank9(cs)) {
                    gen_quiet_nonpawn(PT_K, bk, true, wk, p1, p2, cs, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_bk = mv2[k];
                        if (!on_rank9(old_bk) && !K_ADJ[bk][old_bk]) fn(encode(wk, p1, p2, cs, old_bk, BLACK));
                    }
                }
                if (!has_bp) {
                    gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_cs = mv2[k];
                        if (bqp && on_rank9(old_cs) && !K_ADJ[cs][old_cs]) continue;
                        fn(encode(wk, p1, p2, old_cs, bk, BLACK));
                    }
                    if (royal_c && on_rank9(cs) && on_rank9(bk)) {
                        gen_quiet_nonpawn(PT_Q, cs, true, wk, p1, p2, bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_cs = mv2[k];
                            if (!on_rank9(old_cs) && !K_ADJ[cs][old_cs]) fn(encode(wk, p1, p2, old_cs, bk, BLACK));
                        }
                    }
                }
            }
        };

        std::vector<int32_t> cfg_base_cid(num_cfgs, -1);
        std::atomic<uint64_t> legal_cnt{0};
        std::atomic<uint64_t> counts[6]{};
        int global_p1_last = 0, global_p2_last = 0;

        for (int pr = max_prog; pr >= 0; --pr) {
            const auto& cfgs = prog_cfgs[pr];
            if (cfgs.empty()) continue;

            // Load only needed DepTable5s for this progress slice
            if (has_wp2) {
                for (PieceType pp : TERR_PROM_TYPES) {
                    if (s_need[pr].w_terr && !w_prom_tb[pp].loaded) w_prom_tb[pp].load(tb_dir, pt_a, pp, pt_c, BLACK, threads_n);
                }
                for (PieceType pp : FINAL_PROM_TYPES) {
                    if (pp == PT_B || pp == PT_N || pp == PT_C) continue;
                    if (s_need[pr].w_final && !w_prom_tb[pp].loaded) w_prom_tb[pp].load(tb_dir, pt_a, pp, pt_c, BLACK, threads_n);
                }
            }
            if (has_bp) {
                for (PieceType pp : TERR_PROM_TYPES) {
                    if (s_need[pr].b_terr && !b_prom_tb[pp].loaded) b_prom_tb[pp].load(tb_dir, pt_a, pt_b, pp, WHITE, threads_n);
                }
                for (PieceType pp : FINAL_PROM_TYPES) {
                    if (pp == PT_B || pp == PT_N || pp == PT_C) continue;
                    if (s_need[pr].b_final && !b_prom_tb[pp].loaded) b_prom_tb[pp].load(tb_dir, pt_a, pt_b, pp, WHITE, threads_n);
                }
            }

            // Build per-slice chunks strictly aligned inside each cfg
            struct SliceChunk { uint64_t c0, c1; };
            std::vector<SliceChunk> schunks;
            uint64_t ch_per_cfg = (inner_n + CHUNK_SZ - 1) / CHUNK_SZ;
            schunks.reserve(cfgs.size() * ch_per_cfg);
            for (uint64_t cfg : cfgs) {
                cfg_base_cid[cfg] = static_cast<int32_t>(schunks.size());
                uint64_t base = cfg * inner_n;
                for (uint64_t off = 0; off < inner_n; off += CHUNK_SZ) {
                    schunks.push_back({base + off, base + std::min(inner_n, off + CHUNK_SZ)});
                }
            }
            uint64_t num_sc = schunks.size();
            std::vector<std::atomic<uint8_t>> chunk_active(num_sc);
            for (uint64_t c = 0; c < num_sc; ++c) chunk_active[c].store(0, std::memory_order_relaxed);

            auto parallel_slice = [&](const std::function<void(uint64_t c0, uint64_t c1, uint64_t cid)>& fn) {
                std::atomic<uint64_t> next_c{0};
                int nt = std::max(1, std::min<int>(threads_n, static_cast<int>(num_sc)));
                std::vector<std::thread> ths;
                for (int t = 0; t < nt; ++t) {
                    ths.emplace_back([&]() {
                        while (true) {
                            uint64_t cid = next_c.fetch_add(1);
                            if (cid >= num_sc) break;
                            fn(schunks[cid].c0, schunks[cid].c1, cid);
                        }
                    });
                }
                for (auto& th : ths) th.join();
            };

            auto pre_cid = [&](uint64_t pre) -> uint64_t {
                uint64_t pcfg = pre / inner_n;
                int32_t bc = cfg_base_cid[pcfg];
                if (bc < 0) std::abort();
                return uint64_t(bc) + (pre - pcfg * inner_n) / CHUNK_SZ;
            };

            std::atomic<bool> has_cursed{false};

            // Slice Init Pass
            parallel_slice([&](uint64_t c0, uint64_t c1, uint64_t cid) {
                uint8_t mv[32];
                uint64_t loc_legal = 0;
                bool loc_cursed = false;
                uint8_t c_act = 0;

                for (uint64_t idx = c0; idx < c1; ++idx) {
                    int wk, p1, p2, cs, bk, turn;
                    decode(idx, wk, p1, p2, cs, bk, turn);
                    if (wk == p1 || wk == p2 || wk == cs || wk == bk ||
                        p1 == p2 || p1 == cs || p1 == bk ||
                        p2 == cs || p2 == bk || cs == bk) continue;
                    if (turn == WHITE ? black_in_check(wk, p1, p2, cs, bk) : white_in_check(wk, p1, p2, cs, bk)) continue;
                    ++loc_legal;

                    bool has_win_z = false, has_no_loss_z = false, has_loss_z = false;
                    eval_zeroing(wk, p1, p2, cs, bk, turn, [&](uint8_t ov) {
                        if (ov == W4_LOSS) has_win_z = true;
                        if (ov != W4_WIN) has_no_loss_z = true;
                        if (ov == W4_BLOSS || ov == W4_CWIN) loc_cursed = true;
                        if (ov == W4_WIN) has_loss_z = true;
                    });

                    if (has_win_z) { state[idx] = ST_UNK | F_NEXT; c_act |= CF_NEXT; continue; }
                    if (has_no_loss_z) { state[idx] = ST_UNK | F_NO_LOSS; continue; }

                    bool has_quiet = false;
                    int cnt = 0;
                    if (turn == WHITE) {
                        bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                        gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, cs, bk, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!white_in_check(mv[k], p1, p2, cs, bk)) { has_quiet = true; break; }
                        if (!has_quiet && !has_wp1) {
                            gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv, cnt);
                            for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, mv[k], p2, cs, bk)) { has_quiet = true; break; }
                        }
                        if (!has_quiet && !has_wp2) {
                            gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv, cnt);
                            for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, p1, mv[k], cs, bk)) { has_quiet = true; break; }
                        }
                    } else {
                        bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                        gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, cs, mv[k])) { has_quiet = true; break; }
                        if (!has_quiet && !has_bp) {
                            gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv, cnt);
                            for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, mv[k], bk)) { has_quiet = true; break; }
                        }
                    }

                    if (!has_quiet) {
                        if (has_loss_z) { state[idx] = ST_UNK | F_CAND; c_act |= CF_CAND; }
                        else { state[idx] = ST_LOSS | F_FRONTIER; c_act |= CF_FRONT; }
                    } else {
                        state[idx] = ST_UNK;
                    }
                }
                legal_cnt.fetch_add(loc_legal, std::memory_order_relaxed);
                if (loc_cursed) has_cursed.store(true, std::memory_order_relaxed);
                if (c_act) chunk_active[cid].store(c_act, std::memory_order_relaxed);
            });

            auto run_passes = [&](int start_k, int max_k, uint8_t win_st, uint8_t loss_st, uint8_t req_mask, bool check_k1_init) -> int {
                int last_k = start_k - 1;
                for (int k = start_k; k <= max_k; ++k) {
                    parallel_slice([&](uint64_t c0, uint64_t c1, uint64_t cid) {
                        if (!(chunk_active[cid].load(std::memory_order_relaxed) & CF_FRONT)) return;
                        for (uint64_t idx = c0; idx < c1; ++idx) {
                            uint8_t s = state[idx];
                            if (!(s & F_FRONTIER)) continue;
                            uint8_t st = s & ST_MASK;
                            int wk, p1, p2, cs, bk, turn;
                            decode(idx, wk, p1, p2, cs, bk, turn);
                            if (st == ST_LOSS || st == ST_BLOSS) {
                                emit_quiet_preds(wk, p1, p2, cs, bk, turn, [&](uint64_t pre) {
                                    uint8_t ps = state[pre];
                                    if ((ps & ST_MASK) == ST_UNK && !(ps & F_NEXT)) {
                                        atomic_or_u8(state, pre, F_NEXT);
                                        uint64_t pcid = pre_cid(pre);
                                        if (!(chunk_active[pcid].load(std::memory_order_relaxed) & CF_NEXT))
                                            chunk_active[pcid].fetch_or(CF_NEXT, std::memory_order_relaxed);
                                    }
                                });
                            } else if (st == ST_WIN || st == ST_CWIN) {
                                emit_quiet_preds(wk, p1, p2, cs, bk, turn, [&](uint64_t pre) {
                                    uint8_t ps = state[pre];
                                    if ((ps & ST_MASK) == ST_UNK && !(ps & F_NO_LOSS) && !(ps & F_CAND)) {
                                        atomic_or_u8(state, pre, F_CAND);
                                        uint64_t pcid = pre_cid(pre);
                                        if (!(chunk_active[pcid].load(std::memory_order_relaxed) & CF_CAND))
                                            chunk_active[pcid].fetch_or(CF_CAND, std::memory_order_relaxed);
                                    }
                                });
                            }
                        }
                    });

                    std::atomic<uint64_t> step_ch{0};
                    parallel_slice([&](uint64_t c0, uint64_t c1, uint64_t cid) {
                        uint8_t cf = chunk_active[cid].load(std::memory_order_relaxed);
                        if (!(cf & (CF_FRONT | CF_CAND))) return;
                        uint8_t mv[32];
                        uint64_t ch = 0;
                        bool clear_f = (cf & CF_FRONT) != 0;
                        bool chk_c = (cf & CF_CAND) != 0;
                        for (uint64_t idx = c0; idx < c1; ++idx) {
                            uint8_t s = state[idx];
                            if (clear_f && (s & F_FRONTIER)) { s &= ~F_FRONTIER; state[idx] = s; }
                            if (chk_c && (s & ST_MASK) == ST_UNK && (s & F_CAND)) {
                                int wk, p1, p2, cs, bk, turn;
                                decode(idx, wk, p1, p2, cs, bk, turn);
                                bool all_win = true;
                                int cnt = 0;
                                if (turn == WHITE) {
                                    bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                                    gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, cs, bk, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i) {
                                        if (!white_in_check(mv[i], p1, p2, cs, bk)) {
                                            if (!(req_mask & (1u << (state[encode(mv[i], p1, p2, cs, bk, BLACK)] & ST_MASK)))) all_win = false;
                                        }
                                    }
                                    if (all_win && !has_wp1) {
                                        gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv, cnt);
                                        for (int i = 0; i < cnt && all_win; ++i) {
                                            if (!white_in_check(wk, mv[i], p2, cs, bk)) {
                                                if (!(req_mask & (1u << (state[encode(wk, mv[i], p2, cs, bk, BLACK)] & ST_MASK)))) all_win = false;
                                            }
                                        }
                                    }
                                    if (all_win && !has_wp2) {
                                        gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv, cnt);
                                        for (int i = 0; i < cnt && all_win; ++i) {
                                            if (!white_in_check(wk, p1, mv[i], cs, bk)) {
                                                if (!(req_mask & (1u << (state[encode(wk, p1, mv[i], cs, bk, BLACK)] & ST_MASK)))) all_win = false;
                                            }
                                        }
                                    }
                                } else {
                                    bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                                    gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv, cnt);
                                    for (int i = 0; i < cnt && all_win; ++i) {
                                        if (!black_in_check(wk, p1, p2, cs, mv[i])) {
                                            if (!(req_mask & (1u << (state[encode(wk, p1, p2, cs, mv[i], WHITE)] & ST_MASK)))) all_win = false;
                                        }
                                    }
                                    if (all_win && !has_bp) {
                                        gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv, cnt);
                                        for (int i = 0; i < cnt && all_win; ++i) {
                                            if (!black_in_check(wk, p1, p2, mv[i], bk)) {
                                                if (!(req_mask & (1u << (state[encode(wk, p1, p2, mv[i], bk, WHITE)] & ST_MASK)))) all_win = false;
                                            }
                                        }
                                    }
                                }
                                if (all_win) { state[idx] = loss_st | F_FRONTIER; ++ch; }
                                else state[idx] &= ~F_CAND;
                            }
                        }
                        chunk_active[cid].store((cf & CF_NEXT) | (ch ? CF_FRONT : 0), std::memory_order_relaxed);
                        if (ch) step_ch.fetch_add(ch, std::memory_order_relaxed);
                    });

                    parallel_slice([&](uint64_t c0, uint64_t c1, uint64_t cid) {
                        uint8_t cf = chunk_active[cid].load(std::memory_order_relaxed);
                        if (!(cf & CF_NEXT)) return;
                        uint64_t ch = 0;
                        for (uint64_t idx = c0; idx < c1; ++idx) {
                            uint8_t s = state[idx];
                            if ((s & ST_MASK) == ST_UNK && (s & F_NEXT)) { state[idx] = win_st | F_FRONTIER; ++ch; }
                        }
                        chunk_active[cid].store((cf & ~CF_NEXT) | (ch ? CF_FRONT : 0), std::memory_order_relaxed);
                        if (ch) step_ch.fetch_add(ch, std::memory_order_relaxed);
                    });

                    if (step_ch.load() == 0 && (!check_k1_init || k > 1)) break;
                    last_k = k;
                }
                return last_k;
            };

            int p1_last_k = run_passes(1, 150, ST_WIN, ST_LOSS, (1u << ST_WIN), true);
            global_p1_last = std::max(global_p1_last, p1_last_k);
            bool need_p2 = (p1_last_k == 150) || has_cursed.load();
            int p2_last_k = p1_last_k;
            if (need_p2) {
                parallel_slice([&](uint64_t c0, uint64_t c1, uint64_t cid) {
                    uint8_t add_cf = 0;
                    for (uint64_t idx = c0; idx < c1; ++idx) {
                        uint8_t s = state[idx];
                        if ((s & ST_MASK) != ST_UNK) {
                            if (p1_last_k == 150 && (s & F_FRONTIER)) state[idx] = s | F_DTZ150;
                            continue;
                        }
                        uint8_t new_s = ST_UNK;
                        bool has_draw_z = false, has_cwin_z = false;
                        int wk, p1, p2, cs, bk, turn;
                        decode(idx, wk, p1, p2, cs, bk, turn);
                        eval_zeroing(wk, p1, p2, cs, bk, turn, [&](uint8_t ov) {
                            if (ov == W4_DRAW) has_draw_z = true;
                            else if (ov == W4_BLOSS) has_cwin_z = true;
                        });
                        if (has_cwin_z) { new_s |= F_NEXT; add_cf |= CF_NEXT; }
                        else if (has_draw_z) new_s |= F_NO_LOSS;
                        else { new_s |= F_CAND; add_cf |= CF_CAND; }
                        state[idx] = new_s;
                    }
                    if (add_cf) chunk_active[cid].fetch_or(add_cf, std::memory_order_relaxed);
                });
                p2_last_k = run_passes(151, 2000, ST_CWIN, ST_BLOSS, (1u << ST_WIN) | (1u << ST_CWIN), false);
            }
            global_p2_last = std::max(global_p2_last, p2_last_k);

            // Slice 100% Forward-Bellman Verification!
            parallel_slice([&](uint64_t c0, uint64_t c1, uint64_t) {
                uint8_t mv[32];
                uint64_t lc[6]{};
                for (uint64_t i = c0; i < c1; ++i) {
                    uint8_t st = state[i] & ST_MASK;
                    ++lc[st];
                    if (st == ST_INV) continue;
                    int wk, p1, p2, cs, bk, turn;
                    decode(i, wk, p1, p2, cs, bk, turn);

                    bool has_win = false, has_cw_or_win = false, has_non_loss = false;
                    bool all_win = true, all_cw_or_win = true;
                    int total_deg = 0;

                    auto cons_z = [&](uint8_t ov) {
                        ++total_deg;
                        if (ov == W4_LOSS) { has_win = true; has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false; }
                        else if (ov == W4_BLOSS) { has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false; }
                        else if (ov == W4_DRAW) { has_non_loss = true; all_win = false; all_cw_or_win = false; }
                        else if (ov == W4_CWIN) { all_win = false; }
                    };
                    auto cons_q = [&](uint8_t raw) {
                        uint8_t cst = raw & ST_MASK;
                        bool dtz150 = (raw & F_DTZ150) != 0;
                        ++total_deg;
                        if (cst == ST_LOSS) {
                            if (!dtz150) has_win = true;
                            has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false;
                        } else if (cst == ST_BLOSS) {
                            has_cw_or_win = true; has_non_loss = true; all_win = false; all_cw_or_win = false;
                        } else if (cst == ST_UNK) {
                            has_non_loss = true; all_win = false; all_cw_or_win = false;
                        } else if (cst == ST_CWIN) {
                            all_win = false;
                        } else if (cst == ST_WIN) {
                            if (dtz150) all_win = false;
                        } else std::abort();
                    };

                    eval_zeroing(wk, p1, p2, cs, bk, turn, cons_z);
                    int cnt = 0;
                    if (turn == WHITE) {
                        bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                        gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, cs, bk, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!white_in_check(mv[k], p1, p2, cs, bk)) cons_q(state[encode(mv[k], p1, p2, cs, bk, BLACK)]);
                        if (!has_wp1) {
                            gen_quiet_nonpawn(pt_a, p1, wqp, wk, p2, cs, bk, mv, cnt);
                            for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, mv[k], p2, cs, bk)) cons_q(state[encode(wk, mv[k], p2, cs, bk, BLACK)]);
                        }
                        if (!has_wp2) {
                            gen_quiet_nonpawn(pt_b, p2, false, wk, p1, cs, bk, mv, cnt);
                            for (int k = 0; k < cnt; ++k) if (!white_in_check(wk, p1, mv[k], cs, bk)) cons_q(state[encode(wk, p1, mv[k], cs, bk, BLACK)]);
                        }
                    } else {
                        bool bkp = b_k_pow(bk, cs), bqp = b_q_pow(bk, cs);
                        gen_quiet_nonpawn(PT_K, bk, bkp, wk, p1, p2, cs, mv, cnt);
                        for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, cs, mv[k])) cons_q(state[encode(wk, p1, p2, cs, mv[k], WHITE)]);
                        if (!has_bp) {
                            gen_quiet_nonpawn(pt_c, cs, bqp, wk, p1, p2, bk, mv, cnt);
                            for (int k = 0; k < cnt; ++k) if (!black_in_check(wk, p1, p2, mv[k], bk)) cons_q(state[encode(wk, p1, p2, mv[k], bk, WHITE)]);
                        }
                    }

                    bool ok = true;
                    if (st == ST_WIN) ok = has_win;
                    else if (st == ST_CWIN) ok = !has_win && has_cw_or_win;
                    else if (st == ST_UNK) ok = !has_cw_or_win && !all_cw_or_win && has_non_loss && total_deg > 0;
                    else if (st == ST_LOSS) ok = all_win;
                    else if (st == ST_BLOSS) ok = !all_win && all_cw_or_win;
                    if (!ok) {
                        std::fprintf(stderr, "3v2P VERIFY FAIL %s pr=%d idx=%llu st=%d (w=%d cw=%d nl=%d aw=%d acw=%d deg=%d)\n",
                                     stem.c_str(), pr, (unsigned long long)i, st, has_win, has_cw_or_win, has_non_loss, all_win, all_cw_or_win, total_deg);
                        std::abort();
                    }
                }
                for (int k = 0; k < 6; ++k) counts[k].fetch_add(lc[k], std::memory_order_relaxed);
            });

            for (uint64_t cfg : cfgs) cfg_base_cid[cfg] = -1;

            // Free any DepTable5 no longer needed by remaining slices
            bool keep_w_terr  = (pr > 0) && fut_need[pr - 1].w_terr;
            bool keep_w_final = (pr > 0) && fut_need[pr - 1].w_final;
            bool keep_b_terr  = (pr > 0) && fut_need[pr - 1].b_terr;
            bool keep_b_final = (pr > 0) && fut_need[pr - 1].b_final;
            if (has_wp2) {
                if (!keep_w_terr)  for (PieceType pp : TERR_PROM_TYPES)  w_prom_tb[pp] = DepTable5{};
                if (!keep_w_final) for (PieceType pp : FINAL_PROM_TYPES) if (pp != PT_B && pp != PT_N && pp != PT_C) w_prom_tb[pp] = DepTable5{};
            }
            if (has_bp) {
                if (!keep_b_terr)  for (PieceType pp : TERR_PROM_TYPES)  b_prom_tb[pp] = DepTable5{};
                if (!keep_b_final) for (PieceType pp : FINAL_PROM_TYPES) if (pp != PT_B && pp != PT_N && pp != PT_C) b_prom_tb[pp] = DepTable5{};
            }
        }

        double total_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        uint64_t cw = counts[ST_WIN], ccw = counts[ST_CWIN], cd = counts[ST_UNK], cbl = counts[ST_BLOSS], cl = counts[ST_LOSS];
        bool has_5cls = (ccw > 0 || cbl > 0);
        uint64_t leg = legal_cnt.load();
        std::printf("[5pc 3v2] %s VERIFIED OK (solve=%.2fs [p1=%d p2=%d] verify=0.00s | W=%llu CW=%llu D=%llu BL=%llu L=%llu)\n",
                    stem.c_str(), total_s, global_p1_last, global_p2_last,
                    (unsigned long long)cw, (unsigned long long)ccw, (unsigned long long)cd, (unsigned long long)cbl, (unsigned long long)cl);
        std::fflush(stdout);

        // Free all 4pc/5pc deps before compression
        dep3v1_cache = {}; dep2v2_cache = {};
        for (int i = 0; i < 9; ++i) { w_prom_tb[i] = DepTable5{}; b_prom_tb[i] = DepTable5{}; }

        uint32_t flags = 0;
        if (same_ab) flags |= W5_SAME_AB;
        compress_and_save_w5_strided(out_path, flags, pt_a, pt_b, pt_c, wk_n, dims, solve_strides, n_axes, state, leg, has_5cls, threads_n);
    }
};

// =========================================================================
// Task List & Priority Ordering + Cold Single-Block Prober
// =========================================================================
struct Task5 {
    bool is_4v1;
    PieceType a, b, c;
    std::string stem;
    int tier; // 0 = interesting 3v2, 1 = decisive 3v2, 2 = 4v1
};

std::vector<Task5> all_pawnless_5pc_tasks() {
    std::vector<Task5> list;
    auto is_major = [](PieceType p) { return p == PT_S || p == PT_R || p == PT_M; };
    auto is_minor = [](PieceType p) { return p == PT_B || p == PT_N || p == PT_C; };

    // 189 3v2
    for (int ia = 0; ia < 7; ++ia) {
        for (int ib = ia; ib < 7; ++ib) {
            PieceType a = PAWNLESS_TYPES[ia], b = PAWNLESS_TYPES[ib];
            if (a == PT_Q && b == PT_Q) continue;
            for (int ic = 0; ic < 7; ++ic) {
                PieceType c = PAWNLESS_TYPES[ic];
                bool dec = (a == PT_Q && is_minor(c)) ||
                           ((a == PT_S || a == PT_R) && is_major(b) && is_minor(c)) ||
                           (a == PT_M && b == PT_M && is_minor(c)) ||
                           (a == PT_S && is_minor(b) && is_minor(c));
                std::string st = std::string("K") + pt_char(a) + pt_char(b) + "_K" + pt_char(c);
                list.push_back({false, a, b, c, st, dec ? 1 : 0});
            }
        }
    }
    // 91 pawn 3v2 (tier 3)
    for (int ia = 0; ia < 8; ++ia) {
        for (int ib = ia; ib < 8; ++ib) {
            PieceType a = ALL8_TYPES[ia], b = ALL8_TYPES[ib];
            if (a == PT_Q && b == PT_Q) continue;
            for (int ic = 0; ic < 8; ++ic) {
                PieceType c = ALL8_TYPES[ic];
                if (a != PT_P && b != PT_P && c != PT_P) continue;
                std::string st = std::string("K") + pt_char(a) + pt_char(b) + "_K" + pt_char(c);
                list.push_back({false, a, b, c, st, 3});
            }
        }
    }
    // 77 4v1
    for (int ia = 0; ia < 7; ++ia) {
        for (int ib = ia; ib < 7; ++ib) {
            PieceType a = PAWNLESS_TYPES[ia], b = PAWNLESS_TYPES[ib];
            if (a == PT_Q && b == PT_Q) continue;
            for (int ic = ib; ic < 7; ++ic) {
                PieceType c = PAWNLESS_TYPES[ic];
                std::string st = std::string("K") + pt_char(a) + pt_char(b) + pt_char(c) + "_K";
                list.push_back({true, a, b, c, st, 2});
            }
        }
    }
    std::stable_sort(list.begin(), list.end(), [](const Task5& x, const Task5& y) { return x.tier < y.tier; });
    return list;
}

struct PosPiece { int side; PieceType pt; int sq; };
struct ParsedFEN { std::vector<PosPiece> pcs; int turn = WHITE; };

ParsedFEN parse_fen(const std::string& fen) {
    ParsedFEN out;
    int rank = ROWS - 1, file = 0;
    size_t i = 0;
    while (i < fen.size() && fen[i] != ' ') {
        char c = fen[i++];
        if (c == '/') { --rank; file = 0; }
        else if (c >= '1' && c <= '9') file += (c - '0');
        else {
            PieceType pt = char_to_pt(c);
            if (pt == PT_NONE) std::abort();
            out.pcs.push_back({(c >= 'A' && c <= 'Z') ? WHITE : BLACK, pt, rank * COLS + file});
            ++file;
        }
    }
    while (i < fen.size() && fen[i] == ' ') ++i;
    if (i < fen.size() && fen[i] == 'b') out.turn = BLACK;
    return out;
}

const char* wdl5_str(uint8_t cls, int K) {
    if (K == 3) return cls == 0 ? "LOSS" : (cls == 1 ? "DRAW" : "WIN");
    static const char* names[5] = {"LOSS", "BLESSED_LOSS", "DRAW", "CURSED_WIN", "WIN"};
    return (cls < 5) ? names[cls] : "INVALID";
}

std::pair<uint8_t, int> cold_probe_w5(const fs::path& dir, const ParsedFEN& pos) {
    std::vector<PosPiece> wp, bp;
    for (const auto& pc : pos.pcs) (pc.side == WHITE ? wp : bp).push_back(pc);
    if (pos.pcs.size() != 5) { std::fprintf(stderr, "Need 5 pieces\n"); std::abort(); }

    auto extract_side = [](const std::vector<PosPiece>& list, int& royal_sq, std::vector<std::pair<PieceType, int>>& others) {
        int rk = -1, rq = -1;
        others.clear();
        for (const auto& pc : list) {
            if (pc.pt == PT_K) rk = pc.sq;
            else if (pc.pt == PT_Q) rq = pc.sq;
            else others.push_back({pc.pt, pc.sq});
        }
        if (rk >= 0 && rq >= 0) {
            royal_sq = rk;
            others.insert(others.begin(), {PT_Q, rq});
        } else {
            royal_sq = (rk >= 0) ? rk : rq;
        }
        std::sort(others.begin(), others.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    };

    bool flip_sides = (bp.size() > wp.size());
    const auto& slist = flip_sides ? bp : wp;
    const auto& wlist = flip_sides ? wp : bp;
    int turn = flip_sides ? (1 - pos.turn) : pos.turn;

    int wk = -1; std::vector<std::pair<PieceType, int>> s_oth;
    extract_side(slist, wk, s_oth);
    std::vector<std::pair<PieceType, int>> w_oth;
    int bk = -1;
    extract_side(wlist, bk, w_oth);
    if (flip_sides) {
        wk = FLIP_Y[wk]; for (auto& x : s_oth) x.second = FLIP_Y[x.second];
        bk = FLIP_Y[bk]; for (auto& x : w_oth) x.second = FLIP_Y[x.second];
    }

    bool is_4v1 = (slist.size() == 4);
    if (is_4v1) {
        for (const auto& x : s_oth) if (x.first == PT_P) { std::fprintf(stderr, "Pawn 4v1 5pc not supported\n"); std::abort(); }
    }
    std::string stem;
    PieceType a, b, c;
    int dims[6]{}; int coords[6]{}; int n_axes = 0; bool has_y = false;
    if (!is_4v1) {
        a = s_oth[0].first; b = s_oth[1].first; c = w_oth[0].first;
        int p1 = s_oth[0].second, p2 = s_oth[1].second, cs = w_oth[0].second;
        if ((a == PT_P && p1 < WP_MIN) || (b == PT_P && p2 < WP_MIN) || (c == PT_P && cs >= PAWN_N)) {
            std::fprintf(stderr, "Illegal pawn rank\n"); std::abort();
        }
        stem = std::string("K") + pt_char(a) + pt_char(b) + "_K" + pt_char(c);
        has_y = !(a == PT_Q || c == PT_Q || a == PT_P || b == PT_P || c == PT_P);
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; cs = FLIP_X[cs]; bk = FLIP_X[bk]; }
        if (has_y && (wk / COLS) >= HALF_ROWS) { wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; cs = FLIP_Y[cs]; bk = FLIP_Y[bk]; }
        int wk_id = has_y ? QUAD_ID[wk] : HALF_ID[wk];
        int wk_n = has_y ? 25 : 50;
        if (a == b) {
            n_axes = 5;
            dims[0] = 2; dims[1] = wk_n;
            dims[2] = (a == PT_P) ? PAIR72_N : PAIR90_N;
            dims[3] = (c == PT_P) ? PAWN_N : S;
            dims[4] = S;
            coords[0] = turn; coords[1] = wk_id;
            coords[2] = (a == PT_P) ? PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN] : PAIR90_IDX[p1][p2];
            coords[3] = cs; coords[4] = bk;
        } else {
            n_axes = 6;
            dims[0] = 2; dims[1] = wk_n;
            dims[2] = (a == PT_P) ? PAWN_N : S;
            dims[3] = (b == PT_P) ? PAWN_N : S;
            dims[4] = (c == PT_P) ? PAWN_N : S;
            dims[5] = S;
            coords[0] = turn; coords[1] = wk_id;
            coords[2] = (a == PT_P) ? (p1 - WP_MIN) : p1;
            coords[3] = (b == PT_P) ? (p2 - WP_MIN) : p2;
            coords[4] = cs; coords[5] = bk;
        }
    } else {
        a = s_oth[0].first; b = s_oth[1].first; c = s_oth[2].first;
        int p1 = s_oth[0].second, p2 = s_oth[1].second, p3 = s_oth[2].second;
        stem = std::string("K") + pt_char(a) + pt_char(b) + pt_char(c) + "_K";
        has_y = !(a == PT_Q);
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; p3 = FLIP_X[p3]; bk = FLIP_X[bk]; }
        if (has_y && (wk / COLS) >= HALF_ROWS) { wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; p3 = FLIP_Y[p3]; bk = FLIP_Y[bk]; }
        int wk_id = has_y ? QUAD_ID[wk] : HALF_ID[wk];
        int wk_n = has_y ? 25 : 50;
        if (a == b && b == c) {
            n_axes = 4; dims[0] = 2; dims[1] = wk_n; dims[2] = TRIPLE90_N; dims[3] = S;
            coords[0] = turn; coords[1] = wk_id; coords[2] = triple90_idx(p1, p2, p3); coords[3] = bk;
        } else if (a == b) {
            n_axes = 5; dims[0] = 2; dims[1] = wk_n; dims[2] = PAIR90_N; dims[3] = S; dims[4] = S;
            coords[0] = turn; coords[1] = wk_id; coords[2] = PAIR90_IDX[p1][p2]; coords[3] = p3; coords[4] = bk;
        } else if (b == c) {
            n_axes = 5; dims[0] = 2; dims[1] = wk_n; dims[2] = S; dims[3] = PAIR90_N; dims[4] = S;
            coords[0] = turn; coords[1] = wk_id; coords[2] = p1; coords[3] = PAIR90_IDX[p2][p3]; coords[4] = bk;
        } else {
            n_axes = 6; dims[0] = 2; dims[1] = wk_n; dims[2] = S; dims[3] = S; dims[4] = S; dims[5] = S;
            coords[0] = turn; coords[1] = wk_id; coords[2] = p1; coords[3] = p2; coords[4] = p3; coords[5] = bk;
        }
    }

    fs::path p = dir / (stem + ".mmw5");
    std::FILE* f = std::fopen(p.string().c_str(), "rb");
    if (!f) { std::fprintf(stderr, "Missing %s\n", p.string().c_str()); std::abort(); }
    Mmw5Header h{};
    if (std::fread(&h, 1, sizeof(h), f) != sizeof(h)) std::abort();
    if (std::memcmp(h.magic, "MMW5414\0", 8) != 0 || h.version != 1 || h.n_axes != n_axes) std::abort();

    // Compute permuted linear index using header's axis_perm
    uint64_t idx = coords[0];
    for (int i = 0; i < n_axes - 1; ++i) {
        int ax = h.axis_perm[i];
        idx = idx * dims[ax] + coords[ax];
    }
    uint32_t bl = static_cast<uint32_t>(idx >> h.block_shift);
    uint64_t in_blk = idx - (uint64_t(bl) << h.block_shift);
    uint64_t cnt = std::min<uint64_t>(uint64_t(1) << h.block_shift, h.num_states - (uint64_t(bl) << h.block_shift));

    uint64_t off[2]{};
    std::fseek(f, static_cast<long>(sizeof(Mmw5Header) + bl * sizeof(uint64_t)), SEEK_SET);
    if (std::fread(off, sizeof(uint64_t), 2, f) != 2) std::abort();
    uint64_t pay0 = sizeof(Mmw5Header) + (h.num_blocks + 1) * sizeof(uint64_t);
    std::vector<uint8_t> comp(off[1] - off[0]);
    std::fseek(f, static_cast<long>(pay0 + off[0]), SEEK_SET);
    if (!comp.empty() && std::fread(comp.data(), 1, comp.size(), f) != comp.size()) std::abort();
    std::fclose(f);

    auto dec = decode_w5_block(comp.data(), comp.size(), cnt, h.num_classes);
    return {dec[in_blk], h.num_classes};
}

int main(int argc, char** argv) {
    init_tables();
    std::string mode, probe_fen;
    std::vector<std::string> targets;
    fs::path dir = "d:/Entertainment/mmchess-4/tablebases";
    int threads_n = 16;
    bool force = false, interesting_only = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--build-all") mode = "build-all";
        else if (a == "--build-pawn-3v2") mode = "build-pawn-3v2";
        else if (a == "--build") {
            mode = "build";
            while (i + 1 < argc && argv[i + 1][0] != '-') targets.emplace_back(argv[++i]);
        } else if (a == "--probe" && i + 1 < argc) { mode = "probe"; probe_fen = argv[++i]; }
        else if (a == "--threads" && i + 1 < argc) threads_n = std::atoi(argv[++i]);
        else if (a == "--dir" && i + 1 < argc) dir = argv[++i];
        else if (a == "--force") force = true;
        else if (a == "--interesting-only") interesting_only = true;
    }

    auto all_tasks = all_pawnless_5pc_tasks();
    if (mode == "build-all" || mode == "build" || mode == "build-pawn-3v2") {
        std::vector<Task5> todo;
        for (const auto& t : all_tasks) {
            if (mode == "build") {
                if (std::find(targets.begin(), targets.end(), t.stem) == targets.end()) continue;
            } else if (mode == "build-pawn-3v2") {
                if (t.tier != 3) continue;
            } else {
                if (t.tier > 1) continue;
                if (interesting_only && t.tier > 0) continue;
            }
            fs::path p = dir / (t.stem + ".mmw5");
            if (!force && verify_w5_header_quick(p)) {
                std::printf("[SKIP] %s.mmw5 exists\n", t.stem.c_str());
                continue;
            }
            todo.push_back(t);
        }
        std::printf("[5pc] Running %zu task(s) with %d threads...\n", todo.size(), threads_n);
        for (const auto& t : todo) {
            fs::path p = dir / (t.stem + ".mmw5");
            if (!t.is_4v1) {
                if (t.a == PT_P || t.b == PT_P || t.c == PT_P) Solver3v2Pawn(t.a, t.b, t.c).solve_and_save(dir, p, threads_n);
                else Solver3v2(t.a, t.b, t.c).solve_and_save(dir, p, threads_n);
            } else Solver4v1(t.a, t.b, t.c).solve_and_save(dir, p, threads_n);
        }
        return 0;
    }

    if (mode == "probe") {
        auto t0 = std::chrono::steady_clock::now();
        ParsedFEN pf = parse_fen(probe_fen);
        auto [cls, K] = cold_probe_w5(dir, pf);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("FEN: %s\nResult: %s | K=%d | Probe time: %.3f ms\n", probe_fen.c_str(), wdl5_str(cls, K), K, ms);
        return 0;
    }

    std::printf("Usage:\n"
                "  mmtb5_gen --build <STEM1> [<STEM2> ...] [--threads N] [--dir <dir>] [--force]\n"
                "  mmtb5_gen --build-all [--interesting-only] [--threads N] [--dir <dir>] [--force]\n"
                "  mmtb5_gen --probe \"<FEN>\" [--dir <dir>]\n");
    return 0;
}
