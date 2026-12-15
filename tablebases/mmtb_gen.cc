#include <algorithm>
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
constexpr int WP_MAX = 89;
constexpr int BP_MIN = 0;
constexpr int BP_MAX = 71;

constexpr int WHITE = 0;
constexpr int BLACK = 1;
constexpr int STRONG = 0;
constexpr int WEAK = 1;

constexpr int8_t INVALID = -2;
constexpr int8_t DRAW = 0;
constexpr int8_t WIN = 1;
constexpr int8_t LOSS = -1;

constexpr int BLOCK_SHIFT = 18;
constexpr size_t BLOCK_SIZE = size_t(1) << BLOCK_SHIFT; // 262,144 states/block

enum PieceType : uint8_t {
    PT_K = 0,
    PT_Q = 1,
    PT_S = 2,
    PT_R = 3,
    PT_M = 4,
    PT_B = 5,
    PT_N = 6,
    PT_C = 7,
    PT_P = 8,
    PT_NONE = 255
};

const char* pt_name(PieceType pt) {
    switch (pt) {
        case PT_K: return "K"; case PT_Q: return "Q"; case PT_S: return "S";
        case PT_R: return "R"; case PT_M: return "M"; case PT_B: return "B";
        case PT_N: return "N"; case PT_C: return "C"; case PT_P: return "P";
        default: return "?";
    }
}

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
        case 'K': case 'k': return PT_K;
        case 'Q': case 'q': return PT_Q;
        case 'S': case 's': return PT_S;
        case 'R': case 'r': return PT_R;
        case 'M': case 'm': return PT_M;
        case 'B': case 'b': return PT_B;
        case 'N': case 'n': return PT_N;
        case 'C': case 'c': return PT_C;
        case 'P': case 'p': return PT_P;
        default: return PT_NONE;
    }
}

struct NeighborList {
    uint8_t n = 0;
    uint8_t sq[12]{};
};

NeighborList K_NEI[S];
NeighborList N_NEI[S];
NeighborList M_NEI[S];
bool K_ADJ[S][S];
bool N_ATK[S][S];
bool M_ATK[S][S];
uint8_t FLIP_X[S];
uint8_t FLIP_Y[S];

uint8_t QUAD_SQ[25];
int8_t QUAD_ID[S];
uint8_t HALF_SQ[50];
int8_t HALF_ID[S];

int PAIR90_IDX[S][S];
uint8_t PAIR90_A[S * (S - 1) / 2];
uint8_t PAIR90_B[S * (S - 1) / 2];

int PAIR72_IDX[PAWN_N][PAWN_N];
uint8_t PAIR72_A[PAWN_N * (PAWN_N - 1) / 2];
uint8_t PAIR72_B[PAWN_N * (PAWN_N - 1) / 2];

constexpr int ORTHO[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
constexpr int DIAG[4][2]  = {{1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
constexpr int ALL8[8][2]  = {{1,0},{-1,0},{0,1},{0,-1},{1,1},{1,-1},{-1,1},{-1,-1}};
constexpr int KNIGHT_D[8][2] = {{1,2},{2,1},{2,-1},{1,-2},{-1,-2},{-2,-1},{-2,1},{-1,2}};

constexpr PieceType TERR_PROM_TYPES[3]  = {PT_B, PT_N, PT_C};
constexpr PieceType FINAL_PROM_TYPES[6] = {PT_R, PT_S, PT_M, PT_B, PT_N, PT_C};
constexpr PieceType NON_Q_TYPES[7]      = {PT_S, PT_R, PT_M, PT_B, PT_N, PT_C, PT_P};
constexpr PieceType ALL8_TYPES[8]       = {PT_Q, PT_S, PT_R, PT_M, PT_B, PT_N, PT_C, PT_P};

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
        if (x < HALF_COLS && y < HALF_ROWS) {
            QUAD_SQ[qcnt] = static_cast<uint8_t>(s);
            QUAD_ID[s] = static_cast<int8_t>(qcnt++);
        }
        if (x < HALF_COLS) {
            HALF_SQ[hcnt] = static_cast<uint8_t>(s);
            HALF_ID[s] = static_cast<int8_t>(hcnt++);
        }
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
    for (int a = 0; a < S; ++a) {
        for (int b = a + 1; b < S; ++b) {
            PAIR90_IDX[a][b] = PAIR90_IDX[b][a] = p90;
            PAIR90_A[p90] = static_cast<uint8_t>(a);
            PAIR90_B[p90] = static_cast<uint8_t>(b);
            ++p90;
        }
    }
    int p72 = 0;
    for (int a = 0; a < PAWN_N; ++a) {
        for (int b = a + 1; b < PAWN_N; ++b) {
            PAIR72_IDX[a][b] = PAIR72_IDX[b][a] = p72;
            PAIR72_A[p72] = static_cast<uint8_t>(a);
            PAIR72_B[p72] = static_cast<uint8_t>(b);
            ++p72;
        }
    }
}

inline bool is_dark(int sq) { return ((sq % COLS) + (sq / COLS)) % 2 == 0; }
inline bool on_rank0(int sq) { return sq < COLS; }
inline bool on_rank9(int sq) { return sq >= S - COLS; }
inline bool in_enemy_terr(int sq, int side) {
    int r = sq / COLS;
    return (side == WHITE) ? (r >= 7) : (r <= 2);
}
inline bool on_enemy_back(int sq, int side) {
    return (side == WHITE) ? on_rank9(sq) : on_rank0(sq);
}

std::string sq_alg(int sq) {
    char buf[4];
    std::snprintf(buf, sizeof(buf), "%c%d", 'a' + (sq % COLS), sq / COLS);
    return std::string(buf);
}

// =========================================================================
// Exact MMChess 4.14 Geometry, Attacks, Quiet Moves, and Captures
// =========================================================================
inline bool ray_clear_diag(int px, int py, int tx, int ty, int occ1, int occ2, int occ3) {
    int dx = tx - px, dy = ty - py;
    if (dx == 0 || std::abs(dx) != std::abs(dy)) return false;
    int sx = (dx > 0) ? 1 : -1;
    int sy = (dy > 0) ? 1 : -1;
    int x = px + sx, y = py + sy;
    while (x != tx) {
        int u = y * COLS + x;
        if (u == occ1 || u == occ2 || u == occ3) return false;
        x += sx;
        y += sy;
    }
    return true;
}

inline bool ray_clear_ortho(int px, int py, int tx, int ty, int occ1, int occ2, int occ3) {
    if (px != tx && py != ty) return false;
    if (px == tx && py == ty) return false;
    int sx = (tx > px) ? 1 : (tx < px ? -1 : 0);
    int sy = (ty > py) ? 1 : (ty < py ? -1 : 0);
    int x = px + sx, y = py + sy;
    while (x != tx || y != ty) {
        int u = y * COLS + x;
        if (u == occ1 || u == occ2 || u == occ3) return false;
        x += sx;
        y += sy;
    }
    return true;
}

inline bool piece_attacks(PieceType pt, int side, int p, int target, bool powered, int occ1, int occ2 = -1, int occ3 = -1) {
    if (pt == PT_N) return N_ATK[p][target];
    if (pt == PT_M) return M_ATK[p][target];
    if (pt == PT_P) {
        int px = p % COLS, py = p / COLS;
        int ny = py + (side == WHITE ? 1 : -1);
        int ty = target / COLS, tx = target % COLS;
        return ty == ny && std::abs(tx - px) == 1;
    }
    if (pt == PT_K) {
        if (K_ADJ[p][target]) return true;
        if (!powered) return false;
        return ray_clear_ortho(p % COLS, p / COLS, target % COLS, target / COLS, occ1, occ2, occ3);
    }
    if (pt == PT_Q) {
        if (K_ADJ[p][target]) return true;
        if (!powered) return false;
        return ray_clear_diag(p % COLS, p / COLS, target % COLS, target / COLS, occ1, occ2, occ3);
    }
    int px = p % COLS, py = p / COLS;
    int tx = target % COLS, ty = target / COLS;
    if (pt == PT_B) return ray_clear_diag(px, py, tx, ty, occ1, occ2, occ3);
    if (pt == PT_R) return ray_clear_ortho(px, py, tx, ty, occ1, occ2, occ3);
    if (pt == PT_S) {
        int dx = tx - px, dy = ty - py;
        int ax = std::abs(dx), ay = std::abs(dy);
        if (ax <= 1 && ay <= 1 && (ax + ay > 0)) return true;
        if ((ax == 2 && ay == 0) || (ax == 0 && ay == 2) || (ax == 2 && ay == 2)) {
            int mid = (py + dy / 2) * COLS + (px + dx / 2);
            return mid != occ1 && mid != occ2 && mid != occ3;
        }
        return false;
    }
    if (pt == PT_C) {
        if (px != tx && py != ty) return false;
        if (p == target) return false;
        int sx = (tx > px) ? 1 : (tx < px ? -1 : 0);
        int sy = (ty > py) ? 1 : (ty < py ? -1 : 0);
        int screens = 0;
        int x = px + sx, y = py + sy;
        while (x != tx || y != ty) {
            int u = y * COLS + x;
            if (u == occ1 || u == occ2 || u == occ3) {
                ++screens;
                if (screens > 1) return false;
            }
            x += sx;
            y += sy;
        }
        return screens == 1;
    }
    return false;
}

inline void gen_ray_quiet(const int dirs[4][2], int p, int occ1, int occ2, int occ3, uint8_t* out, int& cnt) {
    int px = p % COLS, py = p / COLS;
    for (int d = 0; d < 4; ++d) {
        int sx = dirs[d][0], sy = dirs[d][1];
        int x = px + sx, y = py + sy;
        while (x >= 0 && x < COLS && y >= 0 && y < ROWS) {
            int u = y * COLS + x;
            if (u == occ1 || u == occ2 || u == occ3) break;
            out[cnt++] = static_cast<uint8_t>(u);
            x += sx;
            y += sy;
        }
    }
}

// Quiet non-pawn moves (symmetric with reverse!)
inline void gen_quiet_nonpawn(PieceType pt, int p, bool powered, int occ1, int occ2, int occ3, uint8_t* out, int& cnt) {
    cnt = 0;
    auto blocked = [&](int u) { return u == occ1 || u == occ2 || u == occ3; };
    if (pt == PT_N) {
        for (int k = 0; k < N_NEI[p].n; ++k) {
            int t = N_NEI[p].sq[k];
            if (!blocked(t)) out[cnt++] = static_cast<uint8_t>(t);
        }
    } else if (pt == PT_M) {
        for (int k = 0; k < M_NEI[p].n; ++k) {
            int t = M_NEI[p].sq[k];
            if (!blocked(t)) out[cnt++] = static_cast<uint8_t>(t);
        }
    } else if (pt == PT_B) {
        gen_ray_quiet(DIAG, p, occ1, occ2, occ3, out, cnt);
    } else if (pt == PT_R || pt == PT_C) {
        gen_ray_quiet(ORTHO, p, occ1, occ2, occ3, out, cnt);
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
            for (int k = 0; k < K_NEI[p].n; ++k) {
                int t = K_NEI[p].sq[k];
                if (!blocked(t)) out[cnt++] = static_cast<uint8_t>(t);
            }
        } else {
            int px = p % COLS, py = p / COLS;
            for (auto& d : DIAG) {
                int nx = px + d[0], ny = py + d[1];
                if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS) {
                    int t = ny * COLS + nx;
                    if (!blocked(t)) out[cnt++] = static_cast<uint8_t>(t);
                }
            }
            gen_ray_quiet(ORTHO, p, occ1, occ2, occ3, out, cnt);
        }
    } else if (pt == PT_Q) {
        if (!powered) {
            for (int k = 0; k < K_NEI[p].n; ++k) {
                int t = K_NEI[p].sq[k];
                if (!blocked(t)) out[cnt++] = static_cast<uint8_t>(t);
            }
        } else {
            int px = p % COLS, py = p / COLS;
            for (auto& d : ORTHO) {
                int nx = px + d[0], ny = py + d[1];
                if (nx >= 0 && nx < COLS && ny >= 0 && ny < ROWS) {
                    int t = ny * COLS + nx;
                    if (!blocked(t)) out[cnt++] = static_cast<uint8_t>(t);
                }
            }
            gen_ray_quiet(DIAG, p, occ1, occ2, occ3, out, cnt);
        }
    }
}

template <typename AttackMidFn>
inline void gen_pawn_pushes(int p, int side, int occ1, int occ2, int occ3, AttackMidFn&& mid_attacked, uint8_t* out, int& cnt) {
    cnt = 0;
    auto blocked = [&](int u) { return u == occ1 || u == occ2 || u == occ3; };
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

template <typename AttackMidFn>
inline void gen_pawn_push_preds(int p, int side, int min_sq, int max_sq, int occ1, int occ2, int occ3, AttackMidFn&& mid_attacked, uint8_t* out, int& cnt) {
    cnt = 0;
    auto blocked = [&](int u) { return u == occ1 || u == occ2 || u == occ3; };
    int step = (side == WHITE) ? COLS : -COLS;
    int old1 = p - step;
    if (old1 >= min_sq && old1 <= max_sq && !blocked(old1)) {
        out[cnt++] = static_cast<uint8_t>(old1);
        if (!in_enemy_terr(old1, side)) {
            int old2 = old1 - step;
            if (old2 >= min_sq && old2 <= max_sq && !blocked(old2) && !mid_attacked(old1)) {
                out[cnt++] = static_cast<uint8_t>(old2);
            }
        }
    }
}

inline bool piece_capture_dest(PieceType pt, int side, int p, int target, bool powered, int occ1, int occ2, uint8_t& land_sq) {
    if (pt == PT_S) {
        int px = p % COLS, py = p / COLS;
        int tx = target % COLS, ty = target / COLS;
        int dx = tx - px, dy = ty - py;
        int ax = std::abs(dx), ay = std::abs(dy);
        if (ax <= 1 && ay <= 1 && (ax + ay > 0)) {
            land_sq = static_cast<uint8_t>(target);
            return true;
        }
        if ((ax == 2 && ay == 0) || (ax == 0 && ay == 2) || (ax == 2 && ay == 2)) {
            int mid = (py + dy / 2) * COLS + (px + dx / 2);
            if (mid != occ1 && mid != occ2) {
                land_sq = static_cast<uint8_t>(mid);
                return true;
            }
        }
        return false;
    }
    if (piece_attacks(pt, side, p, target, powered, occ1, occ2)) {
        land_sq = static_cast<uint8_t>(target);
        return true;
    }
    return false;
}

// =========================================================================
// Compact Binary Format (.mmtb v2)
// =========================================================================
enum MmtbFlags : uint32_t {
    FLAG_IS_3V1       = 1u << 0,
    FLAG_HAS_Y_SYM    = 1u << 1, // QUAD(25) vs HALF(50)
    FLAG_SAME_PAIR    = 1u << 2, // unordered pair in 3v1
    FLAG_IS_3PC       = 1u << 3, // wk_count=90
    FLAG_HALF_TURN    = 1u << 4, // equal-piece 2v2 stores ONLY turn == 0
};

#pragma pack(push, 1)
struct MmtbHeader {
    char magic[8];           // "MMTB414\0"
    uint32_t version;        // 2
    uint32_t flags;
    uint8_t p1;              // PieceType A (in Q..P)
    uint8_t p2;              // PieceType B (255 if 3pc)
    uint8_t wk_count;        // 25, 50, or 90
    uint8_t bytes_per_state; // 1 or 2
    uint8_t block_shift;     // 18 -> 262,144 states/block
    uint8_t p1_sq_count;     // 90 or 72 (0 for same_pair uses PAIR72)
    uint8_t p2_sq_count;     // 90, 72, or 0
    uint8_t reserved0;
    uint64_t num_states;     // stored states on disk
    uint32_t num_blocks;
    uint32_t zstd_level;
    uint64_t checksum;       // FNV-1a 64-bit over raw uncompressed byte stream (pre-fill excluded? No, over exact raw serialized byte buffer)
    uint64_t total_comp_bytes;
    uint64_t reserved1;
};
#pragma pack(pop)
static_assert(sizeof(MmtbHeader) == 64, "MmtbHeader must be 64 bytes");

inline uint64_t fnv1a_64(const uint8_t* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::string tb_filename(bool is_3pc, bool is_3v1, PieceType p1, PieceType p2) {
    if (is_3pc) return std::string("K") + pt_char(p1) + "_K.mmtb";
    if (is_3v1) return std::string("K") + pt_char(p1) + pt_char(p2) + "_K.mmtb";
    return std::string("K") + pt_char(p1) + "_K" + pt_char(p2) + ".mmtb";
}

std::string dtz_filename(bool is_3pc, bool is_3v1, PieceType p1, PieceType p2) {
    if (is_3pc) return std::string("K") + pt_char(p1) + "_K.mmdtz";
    if (is_3v1) return std::string("K") + pt_char(p1) + pt_char(p2) + "_K.mmdtz";
    return std::string("K") + pt_char(p1) + "_K" + pt_char(p2) + ".mmdtz";
}

// Parity encode / decode:
//   res == INVALID (-2): special sentinel during build, forward-filled on disk
//   res == DRAW (0): encoded 0
//   res == WIN  (1): d odd (1, 3, ...) -> val = +(d+1)/2 in 1..127 (1B) or +(d+1) (2B)
//   res == LOSS (-1): d even (0, 2, ...) -> val = -(d/2 + 1) in -1..-127 (1B) or -(d+1) (2B)
inline void decode_val1(int8_t v, int8_t& r, int16_t& d) {
    if (v == 0) { r = DRAW; d = -1; }
    else if (v > 0) { r = WIN; d = static_cast<int16_t>(2 * v - 1); }
    else { r = LOSS; d = static_cast<int16_t>(2 * ((-v) - 1)); }
}

inline void decode_val2(int16_t v, int8_t& r, int16_t& d) {
    if (v == 0) { r = DRAW; d = -1; }
    else if (v > 0) { r = WIN; d = static_cast<int16_t>(v - 1); }
    else { r = LOSS; d = static_cast<int16_t>((-v) - 1); }
}

struct MmtbTable {
    MmtbHeader hdr{};
    std::vector<int8_t> res;
    std::vector<int16_t> dist;
    uint64_t half_states = 0;

    static bool verify_header_quick(const fs::path& path, MmtbHeader* out_hdr = nullptr) {
        std::FILE* f = std::fopen(path.string().c_str(), "rb");
        if (!f) return false;
        MmtbHeader h{};
        bool ok = (std::fread(&h, 1, sizeof(h), f) == sizeof(h));
        std::fclose(f);
        if (!ok) return false;
        if (std::memcmp(h.magic, "MMTB414\0", 8) != 0 || h.version != 2) return false;
        if (out_hdr) *out_hdr = h;
        return true;
    }

    static void save(const fs::path& path,
                     uint32_t flags, PieceType p1, PieceType p2,
                     uint8_t wk_count, uint8_t p1_sq_count, uint8_t p2_sq_count,
                     uint64_t num_stored_states,
                     const std::vector<int8_t>& r_vec,
                     const std::vector<int16_t>& d_vec) {
        int max_ply = -1;
        for (uint64_t i = 0; i < num_stored_states; ++i) {
            if (r_vec[i] == INVALID) continue;
            if (r_vec[i] == WIN) {
                if ((d_vec[i] & 1) == 0) {
                    std::fprintf(stderr, "PARITY BUG: WIN with even d=%d\n", d_vec[i]);
                    std::abort();
                }
            } else if (r_vec[i] == LOSS) {
                if ((d_vec[i] & 1) != 0) {
                    std::fprintf(stderr, "PARITY BUG: LOSS with odd d=%d\n", d_vec[i]);
                    std::abort();
                }
            }
            if (d_vec[i] > max_ply) max_ply = d_vec[i];
        }

        uint8_t bps = (max_ply <= 253) ? 1 : 2;
        uint32_t num_blocks = static_cast<uint32_t>((num_stored_states + BLOCK_SIZE - 1) >> BLOCK_SHIFT);
        std::vector<uint8_t> raw(num_stored_states * bps);

        if (bps == 1) {
            int8_t prev = 0;
            for (uint64_t i = 0; i < num_stored_states; ++i) {
                int8_t v = prev;
                if (r_vec[i] != INVALID) {
                    if (r_vec[i] == DRAW) v = 0;
                    else if (r_vec[i] == WIN) v = static_cast<int8_t>((d_vec[i] + 1) / 2);
                    else v = static_cast<int8_t>(-((d_vec[i] / 2) + 1));
                    prev = v;
                }
                raw[i] = static_cast<uint8_t>(v);
            }
        } else {
            int16_t prev = 0;
            for (uint64_t i = 0; i < num_stored_states; ++i) {
                int16_t v = prev;
                if (r_vec[i] != INVALID) {
                    if (r_vec[i] == DRAW) v = 0;
                    else if (r_vec[i] == WIN) v = static_cast<int16_t>(d_vec[i] + 1);
                    else v = static_cast<int16_t>(-(d_vec[i] + 1));
                    prev = v;
                }
                std::memcpy(&raw[i * 2], &v, 2);
            }
        }

        MmtbHeader h{};
        std::memcpy(h.magic, "MMTB414\0", 8);
        h.version = 2;
        h.flags = flags;
        h.p1 = static_cast<uint8_t>(p1);
        h.p2 = static_cast<uint8_t>(p2);
        h.wk_count = wk_count;
        h.bytes_per_state = bps;
        h.block_shift = BLOCK_SHIFT;
        h.p1_sq_count = p1_sq_count;
        h.p2_sq_count = p2_sq_count;
        h.num_states = num_stored_states;
        h.num_blocks = num_blocks;
        h.zstd_level = 9;
        h.checksum = fnv1a_64(raw.data(), raw.size());

        std::vector<uint64_t> offsets(num_blocks + 1, 0);
        std::vector<uint8_t> payload;
        payload.reserve(raw.size() / 4 + 4096);

        size_t max_blk_bytes = BLOCK_SIZE * bps;
        std::vector<uint8_t> cbuf(ZSTD_compressBound(max_blk_bytes));
        for (uint32_t b = 0; b < num_blocks; ++b) {
            uint64_t s0 = uint64_t(b) << BLOCK_SHIFT;
            uint64_t cnt = std::min<uint64_t>(BLOCK_SIZE, num_stored_states - s0);
            size_t in_bytes = cnt * bps;
            size_t csz = ZSTD_compress(cbuf.data(), cbuf.size(), &raw[s0 * bps], in_bytes, h.zstd_level);
            if (ZSTD_isError(csz)) {
                std::fprintf(stderr, "ZSTD_compress error: %s\n", ZSTD_getErrorName(csz));
                std::abort();
            }
            offsets[b] = payload.size();
            payload.insert(payload.end(), cbuf.begin(), cbuf.begin() + csz);
        }
        offsets[num_blocks] = payload.size();
        h.total_comp_bytes = payload.size();

        fs::path tmp = path;
        tmp += ".tmp";
        std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
        if (!f) { std::perror("fopen .mmtb.tmp"); std::abort(); }
        if (std::fwrite(&h, 1, sizeof(h), f) != sizeof(h) ||
            std::fwrite(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size() ||
            (!payload.empty() && std::fwrite(payload.data(), 1, payload.size(), f) != payload.size())) {
            std::perror("fwrite .mmtb.tmp");
            std::abort();
        }
        std::fclose(f);
        std::error_code ec;
        fs::rename(tmp, path, ec);
        if (ec) {
            fs::remove(path, ec);
            fs::rename(tmp, path);
        }
    }

    void load_full(const fs::path& path) {
        std::FILE* f = std::fopen(path.string().c_str(), "rb");
        if (!f) { std::fprintf(stderr, "Cannot open %s\n", path.string().c_str()); std::abort(); }
        if (std::fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) std::abort();
        if (std::memcmp(hdr.magic, "MMTB414\0", 8) != 0 || hdr.version != 2) {
            std::fprintf(stderr, "Bad MMTB header in %s\n", path.string().c_str());
            std::abort();
        }
        std::vector<uint64_t> offsets(hdr.num_blocks + 1);
        if (std::fread(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size()) std::abort();
        std::vector<uint8_t> payload(hdr.total_comp_bytes);
        if (!payload.empty() && std::fread(payload.data(), 1, payload.size(), f) != payload.size()) std::abort();
        std::fclose(f);

        std::vector<uint8_t> raw(hdr.num_states * hdr.bytes_per_state);
        for (uint32_t b = 0; b < hdr.num_blocks; ++b) {
            uint64_t s0 = uint64_t(b) << hdr.block_shift;
            uint64_t cnt = std::min<uint64_t>(uint64_t(1) << hdr.block_shift, hdr.num_states - s0);
            size_t out_bytes = cnt * hdr.bytes_per_state;
            size_t comp_sz = offsets[b + 1] - offsets[b];
            size_t dsz = ZSTD_decompress(&raw[s0 * hdr.bytes_per_state], out_bytes, &payload[offsets[b]], comp_sz);
            if (ZSTD_isError(dsz) || dsz != out_bytes) {
                std::fprintf(stderr, "ZSTD_decompress fail in %s block %u\n", path.string().c_str(), b);
                std::abort();
            }
        }
        if (fnv1a_64(raw.data(), raw.size()) != hdr.checksum) {
            std::fprintf(stderr, "Checksum mismatch in %s\n", path.string().c_str());
            std::abort();
        }

        half_states = (hdr.flags & FLAG_HALF_TURN) ? hdr.num_states : (hdr.num_states >> 1);
        res.resize(hdr.num_states);
        dist.resize(hdr.num_states);
        if (hdr.bytes_per_state == 1) {
            for (uint64_t i = 0; i < hdr.num_states; ++i) {
                decode_val1(static_cast<int8_t>(raw[i]), res[i], dist[i]);
            }
        } else {
            for (uint64_t i = 0; i < hdr.num_states; ++i) {
                int16_t v = 0;
                std::memcpy(&v, &raw[i * 2], 2);
                decode_val2(v, res[i], dist[i]);
            }
        }
    }

    // Fast cold single-block probe (reads ONLY 1 compressed block from disk!)
    static std::pair<int8_t, int16_t> probe_block(const fs::path& path, MmtbHeader& h_out, uint64_t state_idx) {
        std::FILE* f = std::fopen(path.string().c_str(), "rb");
        if (!f) { std::fprintf(stderr, "Cannot open %s\n", path.string().c_str()); std::abort(); }
        if (std::fread(&h_out, 1, sizeof(h_out), f) != sizeof(h_out)) std::abort();
        if (state_idx >= h_out.num_states) {
            std::fprintf(stderr, "Out-of-bounds probe %llu >= %llu\n", (unsigned long long)state_idx, (unsigned long long)h_out.num_states);
            std::abort();
        }
        uint32_t blk = static_cast<uint32_t>(state_idx >> h_out.block_shift);
        uint64_t in_blk_idx = state_idx - (uint64_t(blk) << h_out.block_shift);
        uint64_t blk_states = std::min<uint64_t>(uint64_t(1) << h_out.block_shift, h_out.num_states - (uint64_t(blk) << h_out.block_shift));

        uint64_t off_pair[2]{};
        std::fseek(f, static_cast<long>(sizeof(MmtbHeader) + blk * sizeof(uint64_t)), SEEK_SET);
        if (std::fread(off_pair, sizeof(uint64_t), 2, f) != 2) std::abort();

        uint64_t payload_start = sizeof(MmtbHeader) + (h_out.num_blocks + 1) * sizeof(uint64_t);
        size_t comp_sz = static_cast<size_t>(off_pair[1] - off_pair[0]);
        std::vector<uint8_t> comp(comp_sz);
        std::fseek(f, static_cast<long>(payload_start + off_pair[0]), SEEK_SET);
        if (std::fread(comp.data(), 1, comp_sz, f) != comp_sz) std::abort();
        std::fclose(f);

        std::vector<uint8_t> raw(blk_states * h_out.bytes_per_state);
        size_t dsz = ZSTD_decompress(raw.data(), raw.size(), comp.data(), comp.size());
        if (ZSTD_isError(dsz) || dsz != raw.size()) std::abort();

        int8_t r = DRAW;
        int16_t d = -1;
        if (h_out.bytes_per_state == 1) {
            decode_val1(static_cast<int8_t>(raw[in_blk_idx]), r, d);
        } else {
            int16_t v = 0;
            std::memcpy(&v, &raw[in_blk_idx * 2], 2);
            decode_val2(v, r, d);
        }
        return {r, d};
    }

    inline std::pair<int8_t, int16_t> get_raw(uint64_t idx) const {
        return {res[idx], dist[idx]};
    }

    static bool verify_dtz_header_quick(const fs::path& path, MmtbHeader* out_hdr = nullptr) {
        std::FILE* f = std::fopen(path.string().c_str(), "rb");
        if (!f) return false;
        MmtbHeader h{};
        bool ok = (std::fread(&h, 1, sizeof(h), f) == sizeof(h));
        std::fclose(f);
        if (!ok) return false;
        if (std::memcmp(h.magic, "MMDZ414\0", 8) != 0 || h.version != 2) return false;
        if (out_hdr) *out_hdr = h;
        return true;
    }

    static void save_dtz(const fs::path& path,
                         uint32_t flags, PieceType p1, PieceType p2,
                         uint8_t wk_count, uint8_t p1_sq_count, uint8_t p2_sq_count,
                         uint64_t num_stored_states,
                         const std::vector<int8_t>& wdl_vec,
                         const std::vector<int16_t>& dtz_vec) {
        int max_dtz = 0;
        for (uint64_t i = 0; i < num_stored_states; ++i) {
            if (wdl_vec[i] == WIN || wdl_vec[i] == LOSS) {
                if (dtz_vec[i] < (wdl_vec[i] == WIN ? 1 : 0)) {
                    std::fprintf(stderr, "DTZ BUG: invalid dtz=%d for wdl=%d at idx=%llu\n",
                                 dtz_vec[i], wdl_vec[i], (unsigned long long)i);
                    std::abort();
                }
                if (dtz_vec[i] > max_dtz) max_dtz = dtz_vec[i];
            }
        }

        uint8_t bps = (max_dtz <= 255) ? 1 : 2;
        uint32_t num_blocks = static_cast<uint32_t>((num_stored_states + BLOCK_SIZE - 1) >> BLOCK_SHIFT);
        std::vector<uint8_t> raw(num_stored_states * bps);

        if (bps == 1) {
            uint8_t prev = 0;
            for (uint64_t i = 0; i < num_stored_states; ++i) {
                uint8_t v = prev;
                if (wdl_vec[i] == WIN || wdl_vec[i] == LOSS) {
                    v = static_cast<uint8_t>(dtz_vec[i]);
                    prev = v;
                }
                raw[i] = v;
            }
        } else {
            uint16_t prev = 0;
            for (uint64_t i = 0; i < num_stored_states; ++i) {
                uint16_t v = prev;
                if (wdl_vec[i] == WIN || wdl_vec[i] == LOSS) {
                    v = static_cast<uint16_t>(dtz_vec[i]);
                    prev = v;
                }
                std::memcpy(&raw[i * 2], &v, 2);
            }
        }

        MmtbHeader h{};
        std::memcpy(h.magic, "MMDZ414\0", 8);
        h.version = 2;
        h.flags = flags;
        h.p1 = static_cast<uint8_t>(p1);
        h.p2 = static_cast<uint8_t>(p2);
        h.wk_count = wk_count;
        h.bytes_per_state = bps;
        h.block_shift = BLOCK_SHIFT;
        h.p1_sq_count = p1_sq_count;
        h.p2_sq_count = p2_sq_count;
        h.num_states = num_stored_states;
        h.num_blocks = num_blocks;
        h.zstd_level = 9;
        h.checksum = fnv1a_64(raw.data(), raw.size());

        std::vector<uint64_t> offsets(num_blocks + 1, 0);
        std::vector<uint8_t> payload;
        payload.reserve(raw.size() / 4 + 4096);

        size_t max_blk_bytes = BLOCK_SIZE * bps;
        std::vector<uint8_t> cbuf(ZSTD_compressBound(max_blk_bytes));
        for (uint32_t b = 0; b < num_blocks; ++b) {
            uint64_t s0 = uint64_t(b) << BLOCK_SHIFT;
            uint64_t cnt = std::min<uint64_t>(BLOCK_SIZE, num_stored_states - s0);
            size_t in_bytes = cnt * bps;
            size_t csz = ZSTD_compress(cbuf.data(), cbuf.size(), &raw[s0 * bps], in_bytes, h.zstd_level);
            if (ZSTD_isError(csz)) {
                std::fprintf(stderr, "ZSTD_compress error (DTZ): %s\n", ZSTD_getErrorName(csz));
                std::abort();
            }
            offsets[b] = payload.size();
            payload.insert(payload.end(), cbuf.begin(), cbuf.begin() + csz);
        }
        offsets[num_blocks] = payload.size();
        h.total_comp_bytes = payload.size();

        fs::path tmp = path;
        tmp += ".tmp";
        std::FILE* f = std::fopen(tmp.string().c_str(), "wb");
        if (!f) { std::perror("fopen .mmdtz.tmp"); std::abort(); }
        if (std::fwrite(&h, 1, sizeof(h), f) != sizeof(h) ||
            std::fwrite(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size() ||
            (!payload.empty() && std::fwrite(payload.data(), 1, payload.size(), f) != payload.size())) {
            std::perror("fwrite .mmdtz.tmp");
            std::abort();
        }
        std::fclose(f);
        std::error_code ec;
        fs::rename(tmp, path, ec);
        if (ec) {
            fs::remove(path, ec);
            fs::rename(tmp, path);
        }
    }

    void load_dtz_full(const fs::path& path) {
        std::FILE* f = std::fopen(path.string().c_str(), "rb");
        if (!f) { std::fprintf(stderr, "Cannot open %s\n", path.string().c_str()); std::abort(); }
        if (std::fread(&hdr, 1, sizeof(hdr), f) != sizeof(hdr)) std::abort();
        if (std::memcmp(hdr.magic, "MMDZ414\0", 8) != 0 || hdr.version != 2) {
            std::fprintf(stderr, "Bad MMDZ header in %s\n", path.string().c_str());
            std::abort();
        }
        std::vector<uint64_t> offsets(hdr.num_blocks + 1);
        if (std::fread(offsets.data(), sizeof(uint64_t), offsets.size(), f) != offsets.size()) std::abort();
        std::vector<uint8_t> payload(hdr.total_comp_bytes);
        if (!payload.empty() && std::fread(payload.data(), 1, payload.size(), f) != payload.size()) std::abort();
        std::fclose(f);

        std::vector<uint8_t> raw(hdr.num_states * hdr.bytes_per_state);
        for (uint32_t b = 0; b < hdr.num_blocks; ++b) {
            uint64_t s0 = uint64_t(b) << hdr.block_shift;
            uint64_t cnt = std::min<uint64_t>(uint64_t(1) << hdr.block_shift, hdr.num_states - s0);
            size_t out_bytes = cnt * hdr.bytes_per_state;
            size_t comp_sz = offsets[b + 1] - offsets[b];
            size_t dsz = ZSTD_decompress(&raw[s0 * hdr.bytes_per_state], out_bytes, &payload[offsets[b]], comp_sz);
            if (ZSTD_isError(dsz) || dsz != out_bytes) {
                std::fprintf(stderr, "ZSTD_decompress fail in %s block %u\n", path.string().c_str(), b);
                std::abort();
            }
        }
        if (fnv1a_64(raw.data(), raw.size()) != hdr.checksum) {
            std::fprintf(stderr, "Checksum mismatch in %s\n", path.string().c_str());
            std::abort();
        }

        half_states = (hdr.flags & FLAG_HALF_TURN) ? hdr.num_states : (hdr.num_states >> 1);
        res.clear();
        dist.resize(hdr.num_states);
        if (hdr.bytes_per_state == 1) {
            for (uint64_t i = 0; i < hdr.num_states; ++i) dist[i] = static_cast<int16_t>(raw[i]);
        } else {
            for (uint64_t i = 0; i < hdr.num_states; ++i) {
                uint16_t v = 0;
                std::memcpy(&v, &raw[i * 2], 2);
                dist[i] = static_cast<int16_t>(v);
            }
        }
    }

    static int16_t probe_dtz_block(const fs::path& path, MmtbHeader& h_out, uint64_t state_idx) {
        std::FILE* f = std::fopen(path.string().c_str(), "rb");
        if (!f) { std::fprintf(stderr, "Cannot open %s\n", path.string().c_str()); std::abort(); }
        if (std::fread(&h_out, 1, sizeof(h_out), f) != sizeof(h_out)) std::abort();
        if (std::memcmp(h_out.magic, "MMDZ414\0", 8) != 0 || h_out.version != 2) std::abort();
        if (state_idx >= h_out.num_states) {
            std::fprintf(stderr, "Out-of-bounds DTZ probe %llu >= %llu\n", (unsigned long long)state_idx, (unsigned long long)h_out.num_states);
            std::abort();
        }
        uint32_t blk = static_cast<uint32_t>(state_idx >> h_out.block_shift);
        uint64_t in_blk_idx = state_idx - (uint64_t(blk) << h_out.block_shift);
        uint64_t blk_states = std::min<uint64_t>(uint64_t(1) << h_out.block_shift, h_out.num_states - (uint64_t(blk) << h_out.block_shift));

        uint64_t off_pair[2]{};
        std::fseek(f, static_cast<long>(sizeof(MmtbHeader) + blk * sizeof(uint64_t)), SEEK_SET);
        if (std::fread(off_pair, sizeof(uint64_t), 2, f) != 2) std::abort();

        uint64_t payload_start = sizeof(MmtbHeader) + (h_out.num_blocks + 1) * sizeof(uint64_t);
        size_t comp_sz = static_cast<size_t>(off_pair[1] - off_pair[0]);
        std::vector<uint8_t> comp(comp_sz);
        std::fseek(f, static_cast<long>(payload_start + off_pair[0]), SEEK_SET);
        if (std::fread(comp.data(), 1, comp_sz, f) != comp_sz) std::abort();
        std::fclose(f);

        std::vector<uint8_t> raw(blk_states * h_out.bytes_per_state);
        size_t dsz = ZSTD_decompress(raw.data(), raw.size(), comp.data(), comp.size());
        if (ZSTD_isError(dsz) || dsz != raw.size()) std::abort();

        if (h_out.bytes_per_state == 1) return static_cast<int16_t>(raw[in_blk_idx]);
        uint16_t v = 0;
        std::memcpy(&v, &raw[in_blk_idx * 2], 2);
        return static_cast<int16_t>(v);
    }

    // Universal lookup in full loaded TB3
    inline std::pair<int8_t, int16_t> lookup_tb3(int sk, int sp, int wk, int turn) const {
        uint64_t idx = uint64_t(turn) * (uint64_t(S) * S * S) + ((uint64_t(sk) * S + sp) * S + wk);
        return {res[idx], dist[idx]};
    }

    // Universal lookup in full loaded TB2v2 (canonical A <= B; handles FLIP_Y+swap when HALF_TURN & turn==1)
    inline std::pair<int8_t, int16_t> lookup_2v2(int wk, int wa, int bk, int bb, int turn) const {
        if ((hdr.flags & FLAG_HALF_TURN) && turn == 1) {
            int nwk = FLIP_Y[bk], nwa = FLIP_Y[bb], nbk = FLIP_Y[wk], nbb = FLIP_Y[wa];
            wk = nwk; wa = nwa; bk = nbk; bb = nbb;
            turn = 0;
        }
        if ((wk % COLS) >= HALF_COLS) {
            wk = FLIP_X[wk]; wa = FLIP_X[wa]; bk = FLIP_X[bk]; bb = FLIP_X[bb];
        }
        if (hdr.flags & FLAG_HAS_Y_SYM) {
            if ((wk / COLS) >= HALF_ROWS) {
                wk = FLIP_Y[wk]; wa = FLIP_Y[wa]; bk = FLIP_Y[bk]; bb = FLIP_Y[bb];
            }
        }
        int wk_id = (hdr.flags & FLAG_HAS_Y_SYM) ? QUAD_ID[wk] : HALF_ID[wk];
        int p1_id = (hdr.p1 == PT_P) ? (wa - WP_MIN) : wa;
        int p2_id = bb;
        uint64_t local = (((uint64_t(wk_id) * hdr.p1_sq_count + p1_id) * hdr.p2_sq_count + p2_id) * S) + bk;
        uint64_t idx = uint64_t(turn) * half_states + local;
        return {res[idx], dist[idx]};
    }

    // Universal lookup in full loaded TB3v1 (canonical A <= B)
    inline std::pair<int8_t, int16_t> lookup_3v1(int wk, int p1, int p2, int bk, int turn) const {
        if ((wk % COLS) >= HALF_COLS) {
            wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; bk = FLIP_X[bk];
        }
        if (hdr.flags & FLAG_HAS_Y_SYM) {
            if ((wk / COLS) >= HALF_ROWS) {
                wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; bk = FLIP_Y[bk];
            }
        }
        int wk_id = (hdr.flags & FLAG_HAS_Y_SYM) ? QUAD_ID[wk] : HALF_ID[wk];
        uint64_t pc = 0, pcnt = 0;
        if (hdr.flags & FLAG_SAME_PAIR) {
            if (hdr.p1 == PT_P) {
                pcnt = PAWN_N * (PAWN_N - 1) / 2;
                pc = PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN];
            } else {
                pcnt = S * (S - 1) / 2;
                pc = PAIR90_IDX[p1][p2];
            }
        } else {
            pcnt = uint64_t(hdr.p1_sq_count) * hdr.p2_sq_count;
            int i1 = (hdr.p1 == PT_P) ? (p1 - WP_MIN) : p1;
            int i2 = (hdr.p2 == PT_P) ? (p2 - WP_MIN) : p2;
            pc = uint64_t(i1) * hdr.p2_sq_count + i2;
        }
        uint64_t local = (uint64_t(wk_id) * pcnt + pc) * S + bk;
        uint64_t idx = uint64_t(turn) * half_states + local;
        return {res[idx], dist[idx]};
    }

    inline int16_t lookup_tb3_dtz(int sk, int sp, int wk, int turn) const {
        uint64_t idx = uint64_t(turn) * (uint64_t(S) * S * S) + ((uint64_t(sk) * S + sp) * S + wk);
        return dist[idx];
    }

    inline int16_t lookup_2v2_dtz(int wk, int wa, int bk, int bb, int turn) const {
        if ((hdr.flags & FLAG_HALF_TURN) && turn == 1) {
            int nwk = FLIP_Y[bk], nwa = FLIP_Y[bb], nbk = FLIP_Y[wk], nbb = FLIP_Y[wa];
            wk = nwk; wa = nwa; bk = nbk; bb = nbb;
            turn = 0;
        }
        if ((wk % COLS) >= HALF_COLS) {
            wk = FLIP_X[wk]; wa = FLIP_X[wa]; bk = FLIP_X[bk]; bb = FLIP_X[bb];
        }
        if (hdr.flags & FLAG_HAS_Y_SYM) {
            if ((wk / COLS) >= HALF_ROWS) {
                wk = FLIP_Y[wk]; wa = FLIP_Y[wa]; bk = FLIP_Y[bk]; bb = FLIP_Y[bb];
            }
        }
        int wk_id = (hdr.flags & FLAG_HAS_Y_SYM) ? QUAD_ID[wk] : HALF_ID[wk];
        int p1_id = (hdr.p1 == PT_P) ? (wa - WP_MIN) : wa;
        int p2_id = bb;
        uint64_t local = (((uint64_t(wk_id) * hdr.p1_sq_count + p1_id) * hdr.p2_sq_count + p2_id) * S) + bk;
        return dist[uint64_t(turn) * half_states + local];
    }

    inline int16_t lookup_3v1_dtz(int wk, int p1, int p2, int bk, int turn) const {
        if ((wk % COLS) >= HALF_COLS) {
            wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; bk = FLIP_X[bk];
        }
        if (hdr.flags & FLAG_HAS_Y_SYM) {
            if ((wk / COLS) >= HALF_ROWS) {
                wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; bk = FLIP_Y[bk];
            }
        }
        int wk_id = (hdr.flags & FLAG_HAS_Y_SYM) ? QUAD_ID[wk] : HALF_ID[wk];
        uint64_t pc = 0, pcnt = 0;
        if (hdr.flags & FLAG_SAME_PAIR) {
            if (hdr.p1 == PT_P) {
                pcnt = PAWN_N * (PAWN_N - 1) / 2;
                pc = PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN];
            } else {
                pcnt = S * (S - 1) / 2;
                pc = PAIR90_IDX[p1][p2];
            }
        } else {
            pcnt = uint64_t(hdr.p1_sq_count) * hdr.p2_sq_count;
            int i1 = (hdr.p1 == PT_P) ? (p1 - WP_MIN) : p1;
            int i2 = (hdr.p2 == PT_P) ? (p2 - WP_MIN) : p2;
            pc = uint64_t(i1) * hdr.p2_sq_count + i2;
        }
        uint64_t local = (uint64_t(wk_id) * pcnt + pc) * S + bk;
        return dist[uint64_t(turn) * half_states + local];
    }
};

// Shared read-only cache of loaded TBs for parallel build stages
struct TBCache {
    fs::path dir;
    std::mutex mu;
    std::vector<std::pair<std::string, std::shared_ptr<const MmtbTable>>> items;

    std::shared_ptr<const MmtbTable> get(const std::string& fname) {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto& [k, v] : items) {
            if (k == fname) return v;
        }
        auto tb = std::make_shared<MmtbTable>();
        tb->load_full(dir / fname);
        items.emplace_back(fname, tb);
        return tb;
    }

    void clear_non_3pc() {
        std::lock_guard<std::mutex> lk(mu);
        items.erase(std::remove_if(items.begin(), items.end(), [](const auto& kv) {
            return (kv.second->hdr.flags & FLAG_IS_3PC) == 0;
        }), items.end());
    }
};

// =========================================================================
// 3-piece DTM solver (all 8: Q, S, R, M, B, N, C, and P)
// =========================================================================
struct TB3Solver {
    static constexpr uint64_t HALF_N3 = uint64_t(S) * S * S;
    static constexpr uint64_t N3 = 2ULL * HALF_N3;

    PieceType pt;
    TBCache& cache;
    std::vector<int8_t> res;
    std::vector<int16_t> dist;

    TB3Solver(PieceType t, TBCache& c) : pt(t), cache(c), res(N3, INVALID), dist(N3, -1) {}

    static inline uint64_t enc3(int sk, int sp, int wk, int turn) {
        return uint64_t(turn) * HALF_N3 + ((uint64_t(sk) * S + sp) * S + wk);
    }
    static inline void dec3(uint64_t idx, int& sk, int& sp, int& wk, int& turn) {
        turn = (idx >= HALF_N3) ? 1 : 0;
        uint64_t l = idx - uint64_t(turn) * HALF_N3;
        wk = static_cast<int>(l % S); l /= S;
        sp = static_cast<int>(l % S);
        sk = static_cast<int>(l / S);
    }

    inline bool is_k_pow(int sk, int sp) const { return pt == PT_Q && !on_rank0(sk) && on_rank0(sp); }
    inline bool is_q_pow(int sk, int sp) const { return pt == PT_Q && !on_rank0(sp) && on_rank0(sk); }
    inline bool weak_in_check(int sk, int sp, int wk) const {
        if (pt == PT_Q) {
            return piece_attacks(PT_K, WHITE, sk, wk, is_k_pow(sk, sp), sp) ||
                   piece_attacks(PT_Q, WHITE, sp, wk, is_q_pow(sk, sp), sk);
        }
        return K_ADJ[sk][wk] || piece_attacks(pt, WHITE, sp, wk, false, sk);
    }

    void solve_and_save(const fs::path& out_path) {
        auto t0 = std::chrono::steady_clock::now();
        std::shared_ptr<const MmtbTable> prom_tbs[9];
        if (pt == PT_P) {
            for (PieceType ptype : FINAL_PROM_TYPES) {
                prom_tbs[ptype] = cache.get(tb_filename(true, false, ptype, PT_NONE));
            }
        }

        std::vector<uint8_t> deg(N3, 0);
        std::vector<int16_t> max_loss_d(N3, 0);
        std::vector<std::vector<uint64_t>> loss_b(256), win_b(256), cap_win_b(256);

        // Init WEAK (turn=1)
        for (int sk = 0; sk < S; ++sk) {
            for (int sp = 0; sp < S; ++sp) {
                if (sk == sp) continue;
                for (int wk = 0; wk < S; ++wk) {
                    if (wk == sk || wk == sp) continue;
                    if (pt != PT_Q && K_ADJ[sk][wk]) continue;
                    uint64_t b = enc3(sk, sp, wk, WEAK);
                    res[b] = DRAW;
                    if (!weak_in_check(sk, sp, wk)) res[enc3(sk, sp, wk, STRONG)] = DRAW;

                    uint8_t nc_deg = 0;
                    bool has_draw_cap = false;
                    for (int k = 0; k < K_NEI[wk].n; ++k) {
                        int nwk = K_NEI[wk].sq[k];
                        if (nwk == sk) {
                            if (pt == PT_Q && !K_ADJ[sp][nwk]) has_draw_cap = true;
                            continue;
                        }
                        if (nwk == sp) {
                            if (!K_ADJ[sk][nwk]) has_draw_cap = true;
                            continue;
                        }
                        if (!weak_in_check(sk, sp, nwk)) ++nc_deg;
                    }
                    if (has_draw_cap) {
                        deg[b] = static_cast<uint8_t>(nc_deg + 1);
                    } else if (nc_deg == 0) {
                        res[b] = LOSS;
                        dist[b] = 0;
                        loss_b[0].push_back(b);
                    } else {
                        deg[b] = nc_deg;
                    }
                }
            }
        }

        // Init STRONG (turn=0)
        uint8_t mv[32];
        for (int sk = 0; sk < S; ++sk) {
            for (int sp = 0; sp < S; ++sp) {
                if (sk == sp) continue;
                bool kp = is_k_pow(sk, sp), qp = is_q_pow(sk, sp);
                for (int wk = 0; wk < S; ++wk) {
                    uint64_t s_idx = enc3(sk, sp, wk, STRONG);
                    if (res[s_idx] == INVALID) continue;

                    uint8_t nc_deg = 0;
                    bool has_win_cap = false, has_draw_cap = false;
                    int16_t min_win_cap = 30000, max_loss_cap = -1;

                    int kcnt = 0;
                    gen_quiet_nonpawn(PT_K, sk, kp, sp, wk, -1, mv, kcnt);
                    for (int k = 0; k < kcnt; ++k) {
                        if (pt != PT_Q && K_ADJ[mv[k]][wk]) continue;
                        ++nc_deg;
                    }
                    int pcnt = 0;
                    if (pt == PT_P) {
                        auto mid_atk = [&](int f1) { return K_ADJ[wk][f1]; };
                        gen_pawn_pushes(sp, WHITE, sk, wk, -1, mid_atk, mv, pcnt);
                        nc_deg = static_cast<uint8_t>(nc_deg + pcnt);
                        for (int k = 0; k < pcnt; ++k) {
                            int nsp = mv[k];
                            if (!in_enemy_terr(nsp, WHITE)) continue;
                            auto check_prom = [&](PieceType ptype) {
                                auto [tr, td] = prom_tbs[ptype]->lookup_tb3(sk, nsp, wk, WEAK);
                                int8_t r = static_cast<int8_t>(-tr);
                                if (r == WIN) {
                                    has_win_cap = true;
                                    if (td + 1 < min_win_cap) min_win_cap = static_cast<int16_t>(td + 1);
                                } else if (r == DRAW) {
                                    has_draw_cap = true;
                                } else {
                                    if (td + 1 > max_loss_cap) max_loss_cap = static_cast<int16_t>(td + 1);
                                }
                            };
                            if (on_rank9(nsp)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) check_prom(pt2);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) check_prom(pt2);
                            }
                        }
                    } else {
                        gen_quiet_nonpawn(pt, sp, qp, sk, wk, -1, mv, pcnt);
                        nc_deg = static_cast<uint8_t>(nc_deg + pcnt);
                    }

                    if (has_win_cap || has_draw_cap) {
                        deg[s_idx] = static_cast<uint8_t>(nc_deg + 1);
                        if (has_win_cap) {
                            if (size_t(min_win_cap + 2) >= cap_win_b.size()) cap_win_b.resize(min_win_cap + 64);
                            cap_win_b[min_win_cap].push_back(s_idx);
                        }
                    } else if (nc_deg == 0) {
                        int16_t fd = (max_loss_cap >= 0) ? max_loss_cap : 0;
                        if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                        res[s_idx] = LOSS;
                        dist[s_idx] = fd;
                        loss_b[fd].push_back(s_idx);
                    } else {
                        deg[s_idx] = nc_deg;
                        max_loss_d[s_idx] = (max_loss_cap >= 0) ? max_loss_cap : 0;
                    }
                }
            }
        }

        auto emit_preds = [&](int sk, int sp, int wk, int turn, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            if (turn == WEAK) {
                bool kp = is_k_pow(sk, sp), qp = is_q_pow(sk, sp);
                gen_quiet_nonpawn(PT_K, sk, kp, sp, wk, -1, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_sk = mv2[k];
                    if (kp && on_rank0(old_sk) && !K_ADJ[sk][old_sk]) continue;
                    fn(enc3(old_sk, sp, wk, STRONG));
                }
                if (pt == PT_Q && on_rank0(sk) && on_rank0(sp)) {
                    gen_quiet_nonpawn(PT_K, sk, true, sp, wk, -1, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        if (!on_rank0(mv2[k]) && !K_ADJ[sk][mv2[k]]) fn(enc3(mv2[k], sp, wk, STRONG));
                    }
                }
                if (pt == PT_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[wk][f1]; };
                    gen_pawn_push_preds(sp, WHITE, 0, S - 1, sk, wk, -1, mid_atk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(enc3(sk, mv2[k], wk, STRONG));
                } else {
                    gen_quiet_nonpawn(pt, sp, qp, sk, wk, -1, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_sp = mv2[k];
                        if (qp && on_rank0(old_sp) && !K_ADJ[sp][old_sp]) continue;
                        fn(enc3(sk, old_sp, wk, STRONG));
                    }
                    if (pt == PT_Q && on_rank0(sp) && on_rank0(sk)) {
                        gen_quiet_nonpawn(PT_Q, sp, true, sk, wk, -1, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            if (!on_rank0(mv2[k]) && !K_ADJ[sp][mv2[k]]) fn(enc3(sk, mv2[k], wk, STRONG));
                        }
                    }
                }
            } else {
                for (int k = 0; k < K_NEI[wk].n; ++k) {
                    fn(enc3(sk, sp, K_NEI[wk].sq[k], WEAK));
                }
            }
        };

        for (size_t d = 0; d < loss_b.size() || d < win_b.size() || d < cap_win_b.size(); ++d) {
            if (d < loss_b.size() && !loss_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= win_b.size()) win_b.resize(nd + 64);
                for (uint64_t child : loss_b[d]) {
                    int sk, sp, wk, turn;
                    dec3(child, sk, sp, wk, turn);
                    emit_preds(sk, sp, wk, turn, [&](uint64_t pre) {
                        if (res[pre] == DRAW) {
                            res[pre] = WIN;
                            dist[pre] = nd;
                            win_b[nd].push_back(pre);
                        }
                    });
                }
                std::vector<uint64_t>().swap(loss_b[d]);
            }
            auto proc_win = [&](uint64_t child, int16_t nd) {
                int sk, sp, wk, turn;
                dec3(child, sk, sp, wk, turn);
                emit_preds(sk, sp, wk, turn, [&](uint64_t pre) {
                    if (res[pre] != DRAW) return;
                    if (nd > max_loss_d[pre]) max_loss_d[pre] = nd;
                    if (--deg[pre] == 0) {
                        int16_t fd = max_loss_d[pre];
                        if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                        res[pre] = LOSS;
                        dist[pre] = fd;
                        loss_b[fd].push_back(pre);
                    }
                });
            };
            if (d < cap_win_b.size() && !cap_win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                for (uint64_t child : cap_win_b[d]) {
                    if (res[child] == DRAW) {
                        res[child] = WIN;
                        dist[child] = static_cast<int16_t>(d);
                        proc_win(child, nd);
                    }
                }
                std::vector<uint64_t>().swap(cap_win_b[d]);
            }
            if (d < win_b.size() && !win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                for (uint64_t child : win_b[d]) proc_win(child, nd);
                std::vector<uint64_t>().swap(win_b[d]);
            }
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();
        verify(prom_tbs);
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        MmtbTable::save(out_path, FLAG_IS_3PC, pt, PT_NONE, S, S, 0, N3, res, dist);
        std::printf("[TB3] %s VERIFIED OK (solve=%.2fs verify=%.2fs)\n", out_path.filename().string().c_str(), solve_s, ver_s);
        std::fflush(stdout);
    }

    void verify(const std::shared_ptr<const MmtbTable> prom_tbs[9]) const {
        uint8_t mv[32];
        for (uint64_t i = 0; i < N3; ++i) {
            int8_t r = res[i];
            if (r == INVALID) continue;
            int sk, sp, wk, turn;
            dec3(i, sk, sp, wk, turn);
            bool kp = is_k_pow(sk, sp), qp = is_q_pow(sk, sp);
            bool has_win = false, all_loss = true;
            int16_t min_w = 30000, max_l = -1;
            int total_deg = 0;

            auto consider = [&](int8_t cr, int16_t cd) {
                ++total_deg;
                if (cr == LOSS) {
                    has_win = true;
                    if (cd + 1 < min_w) min_w = static_cast<int16_t>(cd + 1);
                } else {
                    if (cr != WIN) all_loss = false;
                    if (cr == WIN && cd + 1 > max_l) max_l = static_cast<int16_t>(cd + 1);
                }
            };

            if (turn == STRONG) {
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, sk, kp, sp, wk, -1, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nsk = mv[k];
                    if (pt != PT_Q && K_ADJ[nsk][wk]) continue;
                    uint64_t j = enc3(nsk, sp, wk, WEAK);
                    if (res[j] == INVALID) std::abort();
                    consider(res[j], dist[j]);
                }
                if (pt == PT_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[wk][f1]; };
                    gen_pawn_pushes(sp, WHITE, sk, wk, -1, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nsp = mv[k];
                        uint64_t j = enc3(sk, nsp, wk, WEAK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                        if (in_enemy_terr(nsp, WHITE)) {
                            if (on_rank9(nsp)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) {
                                    auto [tr, td] = prom_tbs[pt2]->lookup_tb3(sk, nsp, wk, WEAK);
                                    consider(tr, td);
                                }
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) {
                                    auto [tr, td] = prom_tbs[pt2]->lookup_tb3(sk, nsp, wk, WEAK);
                                    consider(tr, td);
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(pt, sp, qp, sk, wk, -1, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        uint64_t j = enc3(sk, mv[k], wk, WEAK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                    }
                }
            } else {
                for (int k = 0; k < K_NEI[wk].n; ++k) {
                    int nwk = K_NEI[wk].sq[k];
                    if (nwk == sk) {
                        if (pt == PT_Q && !K_ADJ[sp][nwk]) consider(DRAW, -1);
                        continue;
                    }
                    if (nwk == sp) {
                        if (!K_ADJ[sk][nwk]) consider(DRAW, -1);
                        continue;
                    }
                    if (weak_in_check(sk, sp, nwk)) continue;
                    uint64_t j = enc3(sk, sp, nwk, STRONG);
                    if (res[j] == INVALID) std::abort();
                    consider(res[j], dist[j]);
                }
            }

            int8_t exp_r = has_win ? WIN : (all_loss ? LOSS : DRAW);
            int16_t exp_d = has_win ? min_w : (all_loss ? (total_deg == 0 ? 0 : max_l) : -1);
            if (r != exp_r || dist[i] != exp_d) {
                std::fprintf(stderr, "TB3 verify fail pt=%d (%d,%d,%d,t=%d) got=(%d,%d) exp=(%d,%d)\n",
                             (int)pt, sk, sp, wk, turn, r, dist[i], exp_r, exp_d);
                std::abort();
            }
        }
    }
};

// =========================================================================
// Unified 2-vs-2 solver: White (K + PT_A) vs Black (K + PT_B), A <= B in {Q..P}
// Handles Q vs Q, Q vs *, pawnless, * vs P, and P vs P!
// =========================================================================
template <PieceType PT_A, PieceType PT_B>
struct Solver2v2 {
    static constexpr bool ROYAL_A = (PT_A == PT_Q);
    static constexpr bool ROYAL_B = (PT_B == PT_Q);
    static constexpr bool P1_IS_P = (PT_A == PT_P);
    static constexpr bool P2_IS_P = (PT_B == PT_P);
    static constexpr bool HAS_Y_SYM = !(ROYAL_A || ROYAL_B || P1_IS_P || P2_IS_P);
    static constexpr int WK_COUNT = HAS_Y_SYM ? 25 : 50;
    static constexpr int P1_SQ = P1_IS_P ? PAWN_N : S;
    static constexpr int P2_SQ = P2_IS_P ? PAWN_N : S;
    static constexpr int P1_OFF = P1_IS_P ? WP_MIN : 0;
    static constexpr uint64_t HALF_N4 = uint64_t(WK_COUNT) * uint64_t(P1_SQ) * uint64_t(P2_SQ) * uint64_t(S);
    static constexpr uint64_t N4 = 2ULL * HALF_N4;

    TBCache& cache;
    std::vector<int8_t> res;
    std::vector<int16_t> dist;

    explicit Solver2v2(TBCache& c) : cache(c), res(N4, INVALID), dist(N4, -1) {}

    static inline uint64_t encode(int wk, int wa, int bk, int bb, int turn) {
        if ((wk % COLS) >= HALF_COLS) {
            wk = FLIP_X[wk]; wa = FLIP_X[wa]; bk = FLIP_X[bk]; bb = FLIP_X[bb];
        }
        if constexpr (HAS_Y_SYM) {
            if ((wk / COLS) >= HALF_ROWS) {
                wk = FLIP_Y[wk]; wa = FLIP_Y[wa]; bk = FLIP_Y[bk]; bb = FLIP_Y[bb];
            }
        }
        int wk_id = HAS_Y_SYM ? QUAD_ID[wk] : HALF_ID[wk];
        uint64_t local = (((uint64_t(wk_id) * P1_SQ + (wa - P1_OFF)) * P2_SQ + bb) * S) + bk;
        return uint64_t(turn) * HALF_N4 + local;
    }

    static inline void decode(uint64_t idx, int& wk, int& wa, int& bk, int& bb, int& turn) {
        turn = (idx >= HALF_N4) ? 1 : 0;
        uint64_t l = idx - uint64_t(turn) * HALF_N4;
        bk = static_cast<int>(l % S); l /= S;
        bb = static_cast<int>(l % P2_SQ); l /= P2_SQ;
        wa = static_cast<int>(l % P1_SQ) + P1_OFF; l /= P1_SQ;
        wk = HAS_Y_SYM ? QUAD_SQ[l] : HALF_SQ[l];
    }

    static inline bool w_k_pow(int wk, int wa) { return ROYAL_A && !on_rank0(wk) && on_rank0(wa); }
    static inline bool w_q_pow(int wk, int wa) { return ROYAL_A && !on_rank0(wa) && on_rank0(wk); }
    static inline bool b_k_pow(int bk, int bb) { return ROYAL_B && !on_rank9(bk) && on_rank9(bb); }
    static inline bool b_q_pow(int bk, int bb) { return ROYAL_B && !on_rank9(bb) && on_rank9(bk); }

    static inline bool white_in_check(int wk, int wa, int bk, int bb) {
        if constexpr (ROYAL_A) return false;
        if constexpr (ROYAL_B) {
            return piece_attacks(PT_K, BLACK, bk, wk, b_k_pow(bk, bb), bb, wa) ||
                   piece_attacks(PT_Q, BLACK, bb, wk, b_q_pow(bk, bb), bk, wa);
        }
        return K_ADJ[wk][bk] || piece_attacks(PT_B, BLACK, bb, wk, false, bk, wa);
    }

    static inline bool black_in_check(int wk, int wa, int bk, int bb) {
        if constexpr (ROYAL_B) return false;
        if constexpr (ROYAL_A) {
            return piece_attacks(PT_K, WHITE, wk, bk, w_k_pow(wk, wa), wa, bb) ||
                   piece_attacks(PT_Q, WHITE, wa, bk, w_q_pow(wk, wa), wk, bb);
        }
        return K_ADJ[wk][bk] || piece_attacks(PT_A, WHITE, wa, bk, false, wk, bb);
    }

    struct Deps2v2 {
        std::shared_ptr<const MmtbTable> tb3_A;
        std::shared_ptr<const MmtbTable> tb3_B;
        std::shared_ptr<const MmtbTable> tb3_prom[9];
        std::shared_ptr<const MmtbTable> tb2_wprom[9];
        std::shared_ptr<const MmtbTable> tb2_bprom[9];
    };

    Deps2v2 load_deps() {
        Deps2v2 d;
        d.tb3_A = cache.get(tb_filename(true, false, PT_A, PT_NONE));
        d.tb3_B = (PT_A == PT_B) ? d.tb3_A : cache.get(tb_filename(true, false, PT_B, PT_NONE));
        if constexpr (P1_IS_P || P2_IS_P) {
            for (PieceType pt2 : FINAL_PROM_TYPES) {
                d.tb3_prom[pt2] = cache.get(tb_filename(true, false, pt2, PT_NONE));
            }
        }
        if constexpr (P1_IS_P) {
            for (PieceType pt2 : FINAL_PROM_TYPES) {
                PieceType x = std::min(pt2, PT_B), y = std::max(pt2, PT_B);
                d.tb2_wprom[pt2] = cache.get(tb_filename(false, false, x, y));
            }
        }
        if constexpr (P2_IS_P) {
            for (PieceType pt2 : FINAL_PROM_TYPES) {
                PieceType x = std::min(PT_A, pt2), y = std::max(PT_A, pt2);
                d.tb2_bprom[pt2] = cache.get(tb_filename(false, false, x, y));
            }
        }
        return d;
    }

    // Lookup canonical 2v2 for (White: K + wpt at wa, Black: K + bpt at bb)
    static inline std::pair<int8_t, int16_t> probe_canon_2v2(const MmtbTable& tb, PieceType wpt, PieceType bpt,
                                                               int wk, int wa, int bk, int bb, int turn) {
        if (wpt <= bpt) {
            return tb.lookup_2v2(wk, wa, bk, bb, turn);
        } else {
            return tb.lookup_2v2(FLIP_Y[bk], FLIP_Y[bb], FLIP_Y[wk], FLIP_Y[wa], 1 - turn);
        }
    }

    // Lookup TB3 where side `side_strong` owns remaining (sk, sp) vs opponent (ok)
    static inline std::pair<int8_t, int16_t> probe_canon_tb3(const MmtbTable& tb3, int side_strong,
                                                               int sk, int sp, int ok, int turn) {
        if (side_strong == WHITE) return tb3.lookup_tb3(sk, sp, ok, turn);
        return tb3.lookup_tb3(FLIP_Y[sk], FLIP_Y[sp], FLIP_Y[ok], 1 - turn);
    }

    void solve_and_save(const fs::path& out_path) {
        auto t0 = std::chrono::steady_clock::now();
        Deps2v2 deps = load_deps();
        std::vector<uint8_t> deg(N4, 0);
        std::vector<int16_t> max_loss_d(N4, 0);
        std::vector<std::vector<uint64_t>> loss_b(256), win_b(256), cap_win_b(256);

        uint8_t mv[32];
        for (uint64_t s_idx = 0; s_idx < HALF_N4; ++s_idx) {
            int wk, wa, bk, bb, dummy;
            decode(s_idx, wk, wa, bk, bb, dummy);
            if (wk == wa || wk == bk || wk == bb || wa == bk || wa == bb || bk == bb) continue;

            // --- Init WHITE (turn = 0) ---
            if (ROYAL_B || !black_in_check(wk, wa, bk, bb)) {
                res[s_idx] = DRAW;
                uint8_t nc_deg = 0;
                bool has_win_cap = false, has_draw_cap = false;
                int16_t min_win_cap = 30000, max_loss_cap = -1;
                bool wkp = w_k_pow(wk, wa), wqp = w_q_pow(wk, wa);

                auto cap_out = [&](std::pair<int8_t, int16_t> pr) {
                    int8_t r = static_cast<int8_t>(-pr.first);
                    int16_t d = pr.second;
                    if (r == WIN) {
                        has_win_cap = true;
                        if (d + 1 < min_win_cap) min_win_cap = static_cast<int16_t>(d + 1);
                    } else if (r == DRAW) {
                        has_draw_cap = true;
                    } else {
                        if (d + 1 > max_loss_cap) max_loss_cap = static_cast<int16_t>(d + 1);
                    }
                };

                int cnt = 0;
                // 1) WK quiet + capture
                gen_quiet_nonpawn(PT_K, wk, wkp, wa, bk, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    if (ROYAL_A || !white_in_check(mv[k], wa, bk, bb)) ++nc_deg;
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, WHITE, wk, bb, wkp, wa, bk, land)) {
                    bool ok = true;
                    if constexpr (!ROYAL_A) {
                        if constexpr (ROYAL_B) ok = false; // never called
                        else ok = !K_ADJ[bk][land];
                    }
                    if (ok) cap_out(probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bk, WEAK));
                }
                if constexpr (ROYAL_B) {
                    if (piece_capture_dest(PT_K, WHITE, wk, bk, wkp, wa, bb, land)) {
                        cap_out(probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bb, WEAK));
                    }
                }

                // 2) WA quiet + capture (+ promotions if P1_IS_P)
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) {
                        return K_ADJ[bk][f1] || piece_attacks(PT_B, BLACK, bb, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(wa, WHITE, wk, bk, bb, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nwa = mv[k];
                        if (white_in_check(wk, nwa, bk, bb)) continue;
                        ++nc_deg; // stay P
                        if (in_enemy_terr(nwa, WHITE)) {
                            auto try_wprom = [&](PieceType pt2) {
                                auto pr = probe_canon_2v2(*deps.tb2_wprom[pt2], pt2, PT_B, wk, nwa, bk, bb, BLACK);
                                cap_out(pr);
                            };
                            if (on_rank9(nwa)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) try_wprom(pt2);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) try_wprom(pt2);
                            }
                        }
                    }
                    // White P captures BB
                    int px = wa % COLS, py = wa / COLS;
                    if (py < ROWS - 1) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py + 1) * COLS + nx;
                            if (csq == bb && !K_ADJ[bk][wk]) {
                                cap_out(probe_canon_tb3(*deps.tb3_A, WHITE, wk, csq, bk, WEAK));
                                if (in_enemy_terr(csq, WHITE)) {
                                    auto try_wcap_prom = [&](PieceType pt2) {
                                        cap_out(probe_canon_tb3(*deps.tb3_prom[pt2], WHITE, wk, csq, bk, WEAK));
                                    };
                                    if (on_rank9(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) try_wcap_prom(pt2);
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) try_wcap_prom(pt2);
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, wa, wqp, wk, bk, bb, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        if (ROYAL_A || !white_in_check(wk, mv[k], bk, bb)) ++nc_deg;
                    }
                    if (piece_capture_dest(PT_A, WHITE, wa, bb, wqp, wk, bk, land)) {
                        if (ROYAL_A || !K_ADJ[bk][wk]) {
                            cap_out(probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bk, WEAK));
                        }
                    }
                    if constexpr (ROYAL_B) {
                        if (piece_capture_dest(PT_A, WHITE, wa, bk, wqp, wk, bb, land)) {
                            cap_out(probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bb, WEAK));
                        }
                    }
                }

                if (has_win_cap || has_draw_cap) {
                    deg[s_idx] = static_cast<uint8_t>(nc_deg + 1);
                    if (has_win_cap) {
                        if (size_t(min_win_cap + 2) >= cap_win_b.size()) cap_win_b.resize(min_win_cap + 64);
                        cap_win_b[min_win_cap].push_back(s_idx);
                    }
                } else if (nc_deg == 0) {
                    int16_t fd = (max_loss_cap >= 0) ? max_loss_cap : 0;
                    if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                    res[s_idx] = LOSS;
                    dist[s_idx] = fd;
                    loss_b[fd].push_back(s_idx);
                } else {
                    deg[s_idx] = nc_deg;
                    max_loss_d[s_idx] = (max_loss_cap >= 0) ? max_loss_cap : 0;
                }
            }

            // --- Init BLACK (turn = 1) ---
            uint64_t b_idx = s_idx + HALF_N4;
            if (ROYAL_A || !white_in_check(wk, wa, bk, bb)) {
                res[b_idx] = DRAW;
                uint8_t nc_deg = 0;
                bool has_win_cap = false, has_draw_cap = false;
                int16_t min_win_cap = 30000, max_loss_cap = -1;
                bool wkp = w_k_pow(wk, wa), wqp = w_q_pow(wk, wa);
                bool bkp = b_k_pow(bk, bb), bqp = b_q_pow(bk, bb);

                auto cap_out = [&](std::pair<int8_t, int16_t> pr) {
                    int8_t r = static_cast<int8_t>(-pr.first);
                    int16_t d = pr.second;
                    if (r == WIN) {
                        has_win_cap = true;
                        if (d + 1 < min_win_cap) min_win_cap = static_cast<int16_t>(d + 1);
                    } else if (r == DRAW) {
                        has_draw_cap = true;
                    } else {
                        if (d + 1 > max_loss_cap) max_loss_cap = static_cast<int16_t>(d + 1);
                    }
                };

                int cnt = 0;
                // 1) BK quiet + captures
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, wa, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    if (ROYAL_B || !black_in_check(wk, wa, mv[k], bb)) ++nc_deg;
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, BLACK, bk, wa, bkp, wk, bb, land)) {
                    if (ROYAL_B || !K_ADJ[wk][land]) {
                        cap_out(probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wk, STRONG));
                    }
                }
                if constexpr (ROYAL_A) {
                    if (piece_capture_dest(PT_K, BLACK, bk, wk, bkp, wa, bb, land)) {
                        if (ROYAL_B || !K_ADJ[wa][land]) {
                            cap_out(probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wa, STRONG));
                        }
                    }
                }

                // 2) BB quiet + captures (+ promotions if P2_IS_P)
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) {
                        if constexpr (ROYAL_A) {
                            return piece_attacks(PT_K, WHITE, wk, f1, wkp, wa, bk) ||
                                   piece_attacks(PT_Q, WHITE, wa, f1, wqp, wk, bk);
                        }
                        return K_ADJ[wk][f1] || piece_attacks(PT_A, WHITE, wa, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(bb, BLACK, wk, wa, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nbb = mv[k];
                        if (black_in_check(wk, wa, bk, nbb)) continue;
                        ++nc_deg; // stay P
                        if (in_enemy_terr(nbb, BLACK)) {
                            auto try_bprom = [&](PieceType pt2) {
                                cap_out(probe_canon_2v2(*deps.tb2_bprom[pt2], PT_A, pt2, wk, wa, bk, nbb, WHITE));
                            };
                            if (on_rank0(nbb)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) try_bprom(pt2);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) try_bprom(pt2);
                            }
                        }
                    }
                    int px = bb % COLS, py = bb / COLS;
                    if (py > 0) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py - 1) * COLS + nx;
                            if (csq == wa && !K_ADJ[wk][bk]) {
                                cap_out(probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wk, STRONG));
                                if (in_enemy_terr(csq, BLACK)) {
                                    auto try_bcap_prom = [&](PieceType pt2) {
                                        cap_out(probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wk, STRONG));
                                    };
                                    if (on_rank0(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) try_bcap_prom(pt2);
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) try_bcap_prom(pt2);
                                    }
                                }
                            }
                            if constexpr (ROYAL_A) {
                                if (csq == wk && !K_ADJ[wa][bk]) {
                                    cap_out(probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wa, STRONG));
                                    if (in_enemy_terr(csq, BLACK)) {
                                        auto try_bcap_prom2 = [&](PieceType pt2) {
                                            cap_out(probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wa, STRONG));
                                        };
                                        if (on_rank0(csq)) {
                                            for (PieceType pt2 : FINAL_PROM_TYPES) try_bcap_prom2(pt2);
                                        } else {
                                            for (PieceType pt2 : TERR_PROM_TYPES) try_bcap_prom2(pt2);
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, bb, bqp, wk, wa, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        if (ROYAL_B || !black_in_check(wk, wa, bk, mv[k])) ++nc_deg;
                    }
                    if (piece_capture_dest(PT_B, BLACK, bb, wa, bqp, wk, bk, land)) {
                        if (ROYAL_B || !K_ADJ[wk][bk]) {
                            cap_out(probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wk, STRONG));
                        }
                    }
                    if constexpr (ROYAL_A) {
                        if (piece_capture_dest(PT_B, BLACK, bb, wk, bqp, wa, bk, land)) {
                            if (ROYAL_B || !K_ADJ[wa][bk]) {
                                cap_out(probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wa, STRONG));
                            }
                        }
                    }
                }

                if (has_win_cap || has_draw_cap) {
                    deg[b_idx] = static_cast<uint8_t>(nc_deg + 1);
                    if (has_win_cap) {
                        if (size_t(min_win_cap + 2) >= cap_win_b.size()) cap_win_b.resize(min_win_cap + 64);
                        cap_win_b[min_win_cap].push_back(b_idx);
                    }
                } else if (nc_deg == 0) {
                    int16_t fd = (max_loss_cap >= 0) ? max_loss_cap : 0;
                    if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                    res[b_idx] = LOSS;
                    dist[b_idx] = fd;
                    loss_b[fd].push_back(b_idx);
                } else {
                    deg[b_idx] = nc_deg;
                    max_loss_d[b_idx] = (max_loss_cap >= 0) ? max_loss_cap : 0;
                }
            }
        }

        auto emit_white_preds = [&](int wk, int wa, int bk, int bb, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            bool wkp = w_k_pow(wk, wa), wqp = w_q_pow(wk, wa);

            if constexpr (ROYAL_A) {
                gen_quiet_nonpawn(PT_K, wk, wkp, wa, bk, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (wkp && on_rank0(old_wk) && !K_ADJ[wk][old_wk]) continue;
                    fn(encode(old_wk, wa, bk, bb, WHITE));
                }
                if (on_rank0(wk) && on_rank0(wa)) {
                    gen_quiet_nonpawn(PT_K, wk, true, wa, bk, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (!on_rank0(old_wk) && !K_ADJ[wk][old_wk]) fn(encode(old_wk, wa, bk, bb, WHITE));
                    }
                }
                if ((wk % COLS) <= 3) {
                    int uf_wk = FLIP_X[wk], uf_wa = FLIP_X[wa], uf_bk = FLIP_X[bk], uf_bb = FLIP_X[bb];
                    bool uf_kp = w_k_pow(uf_wk, uf_wa);
                    gen_quiet_nonpawn(PT_K, uf_wk, uf_kp, uf_wa, uf_bk, uf_bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (uf_kp && on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) continue;
                        fn(encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                    }
                    if (on_rank0(uf_wk) && on_rank0(uf_wa)) {
                        gen_quiet_nonpawn(PT_K, uf_wk, true, uf_wa, uf_bk, uf_bb, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) fn(encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                        }
                    }
                }
                gen_quiet_nonpawn(PT_Q, wa, wqp, wk, bk, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wa = mv2[k];
                    if (wqp && on_rank0(old_wa) && !K_ADJ[wa][old_wa]) continue;
                    fn(encode(wk, old_wa, bk, bb, WHITE));
                }
                if (on_rank0(wa) && on_rank0(wk)) {
                    gen_quiet_nonpawn(PT_Q, wa, true, wk, bk, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wa = mv2[k];
                        if (!on_rank0(old_wa) && !K_ADJ[wa][old_wa]) fn(encode(wk, old_wa, bk, bb, WHITE));
                    }
                }
            } else {
                // WK symmetry checks
                gen_quiet_nonpawn(PT_K, wk, false, wa, bk, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (HAS_Y_SYM && (old_wk / COLS) >= HALF_ROWS) continue;
                    fn(encode(old_wk, wa, bk, bb, WHITE));
                }
                if ((wk % COLS) == 3) {
                    int uf_wk = FLIP_X[wk], uf_wa = FLIP_X[wa], uf_bk = FLIP_X[bk], uf_bb = FLIP_X[bb];
                    gen_quiet_nonpawn(PT_K, uf_wk, false, uf_wa, uf_bk, uf_bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) == 4 && (!HAS_Y_SYM || (old_wk / COLS) < HALF_ROWS)) {
                            fn(encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                        }
                    }
                }
                if constexpr (HAS_Y_SYM) {
                    if ((wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[wk], uf_wa = FLIP_Y[wa], uf_bk = FLIP_Y[bk], uf_bb = FLIP_Y[bb];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_wa, uf_bk, uf_bb, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk / COLS) == 4 && (old_wk % COLS) < HALF_COLS) {
                                fn(encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                            }
                        }
                    }
                    if ((wk % COLS) == 3 && (wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[FLIP_X[wk]], uf_wa = FLIP_Y[FLIP_X[wa]];
                        int uf_bk = FLIP_Y[FLIP_X[bk]], uf_bb = FLIP_Y[FLIP_X[bb]];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_wa, uf_bk, uf_bb, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) == 4 && (old_wk / COLS) == 4) {
                                fn(encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                            }
                        }
                    }
                }
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) {
                        return K_ADJ[bk][f1] || piece_attacks(PT_B, BLACK, bb, f1, false, wk, bk);
                    };
                    gen_pawn_push_preds(wa, WHITE, WP_MIN, WP_MAX, wk, bk, bb, mid_atk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, mv2[k], bk, bb, WHITE));
                } else {
                    gen_quiet_nonpawn(PT_A, wa, false, wk, bk, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, mv2[k], bk, bb, WHITE));
                }
            }
        };

        auto emit_black_preds = [&](int wk, int wa, int bk, int bb, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            bool bkp = b_k_pow(bk, bb), bqp = b_q_pow(bk, bb);
            bool wkp = w_k_pow(wk, wa), wqp = w_q_pow(wk, wa);

            if constexpr (ROYAL_B) {
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, wa, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_bk = mv2[k];
                    if (bkp && on_rank9(old_bk) && !K_ADJ[bk][old_bk]) continue;
                    fn(encode(wk, wa, old_bk, bb, BLACK));
                }
                if (on_rank9(bk) && on_rank9(bb)) {
                    gen_quiet_nonpawn(PT_K, bk, true, wk, wa, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_bk = mv2[k];
                        if (!on_rank9(old_bk) && !K_ADJ[bk][old_bk]) fn(encode(wk, wa, old_bk, bb, BLACK));
                    }
                }
                gen_quiet_nonpawn(PT_Q, bb, bqp, wk, wa, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_bb = mv2[k];
                    if (bqp && on_rank9(old_bb) && !K_ADJ[bb][old_bb]) continue;
                    fn(encode(wk, wa, bk, old_bb, BLACK));
                }
                if (on_rank9(bb) && on_rank9(bk)) {
                    gen_quiet_nonpawn(PT_Q, bb, true, wk, wa, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_bb = mv2[k];
                        if (!on_rank9(old_bb) && !K_ADJ[bb][old_bb]) fn(encode(wk, wa, bk, old_bb, BLACK));
                    }
                }
            } else {
                gen_quiet_nonpawn(PT_K, bk, false, wk, wa, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(encode(wk, wa, mv2[k], bb, BLACK));
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) {
                        if constexpr (ROYAL_A) {
                            return piece_attacks(PT_K, WHITE, wk, f1, wkp, wa, bk) ||
                                   piece_attacks(PT_Q, WHITE, wa, f1, wqp, wk, bk);
                        }
                        return K_ADJ[wk][f1] || piece_attacks(PT_A, WHITE, wa, f1, false, wk, bk);
                    };
                    gen_pawn_push_preds(bb, BLACK, BP_MIN, BP_MAX, wk, wa, bk, mid_atk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, wa, bk, mv2[k], BLACK));
                } else {
                    gen_quiet_nonpawn(PT_B, bb, false, wk, wa, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, wa, bk, mv2[k], BLACK));
                }
            }
        };

        for (size_t d = 0; d < loss_b.size() || d < win_b.size() || d < cap_win_b.size(); ++d) {
            if (d < loss_b.size() && !loss_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= win_b.size()) win_b.resize(nd + 64);
                for (uint64_t child : loss_b[d]) {
                    int wk, wa, bk, bb, turn;
                    decode(child, wk, wa, bk, bb, turn);
                    auto mark_win = [&](uint64_t pre) {
                        if (res[pre] == DRAW) {
                            res[pre] = WIN;
                            dist[pre] = nd;
                            win_b[nd].push_back(pre);
                        }
                    };
                    if (turn == BLACK) emit_white_preds(wk, wa, bk, bb, mark_win);
                    else emit_black_preds(wk, wa, bk, bb, mark_win);
                }
                std::vector<uint64_t>().swap(loss_b[d]);
            }

            auto proc_win = [&](uint64_t child, int16_t nd) {
                int wk, wa, bk, bb, turn;
                decode(child, wk, wa, bk, bb, turn);
                auto dec_pre = [&](uint64_t pre) {
                    if (res[pre] != DRAW) return;
                    if (nd > max_loss_d[pre]) max_loss_d[pre] = nd;
                    if (--deg[pre] == 0) {
                        int16_t fd = max_loss_d[pre];
                        if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                        res[pre] = LOSS;
                        dist[pre] = fd;
                        loss_b[fd].push_back(pre);
                    }
                };
                if (turn == BLACK) emit_white_preds(wk, wa, bk, bb, dec_pre);
                else emit_black_preds(wk, wa, bk, bb, dec_pre);
            };

            if (d < cap_win_b.size() && !cap_win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                for (uint64_t child : cap_win_b[d]) {
                    if (res[child] == DRAW) {
                        res[child] = WIN;
                        dist[child] = static_cast<int16_t>(d);
                        proc_win(child, nd);
                    }
                }
                std::vector<uint64_t>().swap(cap_win_b[d]);
            }
            if (d < win_b.size() && !win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                for (uint64_t child : win_b[d]) proc_win(child, nd);
                std::vector<uint64_t>().swap(win_b[d]);
            }
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();
        verify(deps);
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        uint32_t flags = 0;
        if constexpr (HAS_Y_SYM) flags |= FLAG_HAS_Y_SYM;
        if constexpr (PT_A == PT_B) flags |= FLAG_HALF_TURN;
        uint64_t store_n = (PT_A == PT_B) ? HALF_N4 : N4;
        MmtbTable::save(out_path, flags, PT_A, PT_B, WK_COUNT, P1_SQ, P2_SQ, store_n, res, dist);
        std::printf("[2v2] %s VERIFIED OK (solve=%.2fs verify=%.2fs)\n", out_path.filename().string().c_str(), solve_s, ver_s);
        std::fflush(stdout);
    }

    void verify(const Deps2v2& deps) const {
        uint8_t mv[32];
        for (uint64_t i = 0; i < N4; ++i) {
            int8_t r = res[i];
            if (r == INVALID) continue;
            int wk, wa, bk, bb, turn;
            decode(i, wk, wa, bk, bb, turn);
            bool has_win = false, all_loss = true;
            int16_t min_w = 30000, max_l = -1;
            int total_deg = 0;

            auto consider = [&](int8_t cr, int16_t cd) {
                ++total_deg;
                if (cr == LOSS) {
                    has_win = true;
                    if (cd + 1 < min_w) min_w = static_cast<int16_t>(cd + 1);
                } else {
                    if (cr != WIN) all_loss = false;
                    if (cr == WIN && cd + 1 > max_l) max_l = static_cast<int16_t>(cd + 1);
                }
            };

            if (turn == WHITE) {
                bool wkp = w_k_pow(wk, wa), wqp = w_q_pow(wk, wa);
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, wa, bk, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nwk = mv[k];
                    if (!ROYAL_A && white_in_check(nwk, wa, bk, bb)) continue;
                    uint64_t j = encode(nwk, wa, bk, bb, BLACK);
                    if (res[j] == INVALID) std::abort();
                    consider(res[j], dist[j]);
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, WHITE, wk, bb, wkp, wa, bk, land)) {
                    if (ROYAL_A || !K_ADJ[bk][land]) {
                        auto pr = probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bk, WEAK);
                        consider(pr.first, pr.second);
                    }
                }
                if constexpr (ROYAL_B) {
                    if (piece_capture_dest(PT_K, WHITE, wk, bk, wkp, wa, bb, land)) {
                        auto pr = probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bb, WEAK);
                        consider(pr.first, pr.second);
                    }
                }

                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) {
                        return K_ADJ[bk][f1] || piece_attacks(PT_B, BLACK, bb, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(wa, WHITE, wk, bk, bb, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nwa = mv[k];
                        if (white_in_check(wk, nwa, bk, bb)) continue;
                        uint64_t j = encode(wk, nwa, bk, bb, BLACK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                        if (in_enemy_terr(nwa, WHITE)) {
                            if (on_rank9(nwa)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) {
                                    auto pr = probe_canon_2v2(*deps.tb2_wprom[pt2], pt2, PT_B, wk, nwa, bk, bb, BLACK);
                                    consider(pr.first, pr.second);
                                }
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) {
                                    auto pr = probe_canon_2v2(*deps.tb2_wprom[pt2], pt2, PT_B, wk, nwa, bk, bb, BLACK);
                                    consider(pr.first, pr.second);
                                }
                            }
                        }
                    }
                    int px = wa % COLS, py = wa / COLS;
                    if (py < ROWS - 1) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py + 1) * COLS + nx;
                            if (csq == bb && !K_ADJ[bk][wk]) {
                                auto pr = probe_canon_tb3(*deps.tb3_A, WHITE, wk, csq, bk, WEAK);
                                consider(pr.first, pr.second);
                                if (in_enemy_terr(csq, WHITE)) {
                                    if (on_rank9(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) {
                                            auto pr2 = probe_canon_tb3(*deps.tb3_prom[pt2], WHITE, wk, csq, bk, WEAK);
                                            consider(pr2.first, pr2.second);
                                        }
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) {
                                            auto pr2 = probe_canon_tb3(*deps.tb3_prom[pt2], WHITE, wk, csq, bk, WEAK);
                                            consider(pr2.first, pr2.second);
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, wa, wqp, wk, bk, bb, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nwa = mv[k];
                        if (!ROYAL_A && white_in_check(wk, nwa, bk, bb)) continue;
                        uint64_t j = encode(wk, nwa, bk, bb, BLACK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                    }
                    if (piece_capture_dest(PT_A, WHITE, wa, bb, wqp, wk, bk, land)) {
                        if (ROYAL_A || !K_ADJ[bk][wk]) {
                            auto pr = probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bk, WEAK);
                            consider(pr.first, pr.second);
                        }
                    }
                    if constexpr (ROYAL_B) {
                        if (piece_capture_dest(PT_A, WHITE, wa, bk, wqp, wk, bb, land)) {
                            auto pr = probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bb, WEAK);
                            consider(pr.first, pr.second);
                        }
                    }
                }
            } else {
                bool wkp = w_k_pow(wk, wa), wqp = w_q_pow(wk, wa);
                bool bkp = b_k_pow(bk, bb), bqp = b_q_pow(bk, bb);
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, wa, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nbk = mv[k];
                    if (!ROYAL_B && black_in_check(wk, wa, nbk, bb)) continue;
                    uint64_t j = encode(wk, wa, nbk, bb, WHITE);
                    if (res[j] == INVALID) std::abort();
                    consider(res[j], dist[j]);
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, BLACK, bk, wa, bkp, wk, bb, land)) {
                    if (ROYAL_B || !K_ADJ[wk][land]) {
                        auto pr = probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wk, STRONG);
                        consider(pr.first, pr.second);
                    }
                }
                if constexpr (ROYAL_A) {
                    if (piece_capture_dest(PT_K, BLACK, bk, wk, bkp, wa, bb, land)) {
                        if (ROYAL_B || !K_ADJ[wa][land]) {
                            auto pr = probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wa, STRONG);
                            consider(pr.first, pr.second);
                        }
                    }
                }

                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) {
                        if constexpr (ROYAL_A) {
                            return piece_attacks(PT_K, WHITE, wk, f1, wkp, wa, bk) ||
                                   piece_attacks(PT_Q, WHITE, wa, f1, wqp, wk, bk);
                        }
                        return K_ADJ[wk][f1] || piece_attacks(PT_A, WHITE, wa, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(bb, BLACK, wk, wa, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nbb = mv[k];
                        if (black_in_check(wk, wa, bk, nbb)) continue;
                        uint64_t j = encode(wk, wa, bk, nbb, WHITE);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                        if (in_enemy_terr(nbb, BLACK)) {
                            if (on_rank0(nbb)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) {
                                    auto pr = probe_canon_2v2(*deps.tb2_bprom[pt2], PT_A, pt2, wk, wa, bk, nbb, WHITE);
                                    consider(pr.first, pr.second);
                                }
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) {
                                    auto pr = probe_canon_2v2(*deps.tb2_bprom[pt2], PT_A, pt2, wk, wa, bk, nbb, WHITE);
                                    consider(pr.first, pr.second);
                                }
                            }
                        }
                    }
                    int px = bb % COLS, py = bb / COLS;
                    if (py > 0) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py - 1) * COLS + nx;
                            if (csq == wa && !K_ADJ[wk][bk]) {
                                auto pr = probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wk, STRONG);
                                consider(pr.first, pr.second);
                                if (in_enemy_terr(csq, BLACK)) {
                                    if (on_rank0(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) {
                                            auto pr2 = probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wk, STRONG);
                                            consider(pr2.first, pr2.second);
                                        }
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) {
                                            auto pr2 = probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wk, STRONG);
                                            consider(pr2.first, pr2.second);
                                        }
                                    }
                                }
                            }
                            if constexpr (ROYAL_A) {
                                if (csq == wk && !K_ADJ[wa][bk]) {
                                    auto pr = probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wa, STRONG);
                                    consider(pr.first, pr.second);
                                    if (in_enemy_terr(csq, BLACK)) {
                                        if (on_rank0(csq)) {
                                            for (PieceType pt2 : FINAL_PROM_TYPES) {
                                                auto pr2 = probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wa, STRONG);
                                                consider(pr2.first, pr2.second);
                                            }
                                        } else {
                                            for (PieceType pt2 : TERR_PROM_TYPES) {
                                                auto pr2 = probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wa, STRONG);
                                                consider(pr2.first, pr2.second);
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, bb, bqp, wk, wa, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nbb = mv[k];
                        if (!ROYAL_B && black_in_check(wk, wa, bk, nbb)) continue;
                        uint64_t j = encode(wk, wa, bk, nbb, WHITE);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                    }
                    if (piece_capture_dest(PT_B, BLACK, bb, wa, bqp, wk, bk, land)) {
                        if (ROYAL_B || !K_ADJ[wk][bk]) {
                            auto pr = probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wk, STRONG);
                            consider(pr.first, pr.second);
                        }
                    }
                    if constexpr (ROYAL_A) {
                        if (piece_capture_dest(PT_B, BLACK, bb, wk, bqp, wa, bk, land)) {
                            if (ROYAL_B || !K_ADJ[wa][bk]) {
                                auto pr = probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wa, STRONG);
                                consider(pr.first, pr.second);
                            }
                        }
                    }
                }
            }

            // Equal-piece mirror check
            if constexpr (PT_A == PT_B) {
                uint64_t j = encode(FLIP_Y[bk], FLIP_Y[bb], FLIP_Y[wk], FLIP_Y[wa], 1 - turn);
                if (res[j] != r || dist[j] != dist[i]) {
                    std::fprintf(stderr, "2v2 EQUAL SYM MISMATCH (%d,%d,%d,%d,t=%d)\n", wk, wa, bk, bb, turn);
                    std::abort();
                }
            }

            int8_t exp_r = has_win ? WIN : (all_loss ? LOSS : DRAW);
            int16_t exp_d = has_win ? min_w : (all_loss ? (total_deg == 0 ? 0 : max_l) : -1);
            if (r != exp_r || dist[i] != exp_d) {
                std::fprintf(stderr, "2v2 VERIFY FAIL A=%d B=%d (%d,%d,%d,%d,t=%d) got=(%d,%d) exp=(%d,%d)\n",
                             (int)PT_A, (int)PT_B, wk, wa, bk, bb, turn, r, dist[i], exp_r, exp_d);
                std::abort();
            }
        }
    }
};

// =========================================================================
// Unified 3-vs-1 solver: White (K + PT_A + PT_B) vs Black (lone K), A <= B (not Q+Q)
// =========================================================================
template <PieceType PT_A, PieceType PT_B>
struct Solver3v1 {
    static constexpr bool ROYAL_A = (PT_A == PT_Q);
    static constexpr bool SAME_PAIR = (PT_A == PT_B);
    static constexpr bool P1_IS_P = (PT_A == PT_P);
    static constexpr bool P2_IS_P = (PT_B == PT_P);
    static constexpr bool HAS_Y_SYM = !(ROYAL_A || P1_IS_P || P2_IS_P);
    static constexpr int WK_COUNT = HAS_Y_SYM ? 25 : 50;
    static constexpr int P1_SQ = P1_IS_P ? PAWN_N : S;
    static constexpr int P2_SQ = P2_IS_P ? PAWN_N : S;
    static constexpr int P_COUNT =
        SAME_PAIR ? (P1_IS_P ? (PAWN_N * (PAWN_N - 1) / 2) : (S * (S - 1) / 2))
                  : (P1_SQ * P2_SQ);
    static constexpr uint64_t HALF_N4 = uint64_t(WK_COUNT) * uint64_t(P_COUNT) * uint64_t(S);
    static constexpr uint64_t N4 = 2ULL * HALF_N4;

    TBCache& cache;
    std::vector<int8_t> res;
    std::vector<int16_t> dist;

    explicit Solver3v1(TBCache& c) : cache(c), res(N4, INVALID), dist(N4, -1) {}

    static inline uint64_t encode(int wk, int p1, int p2, int bk, int turn) {
        if ((wk % COLS) >= HALF_COLS) {
            wk = FLIP_X[wk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; bk = FLIP_X[bk];
        }
        if constexpr (HAS_Y_SYM) {
            if ((wk / COLS) >= HALF_ROWS) {
                wk = FLIP_Y[wk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; bk = FLIP_Y[bk];
            }
        }
        int wk_id = HAS_Y_SYM ? QUAD_ID[wk] : HALF_ID[wk];
        uint64_t pc = 0;
        if constexpr (SAME_PAIR) {
            if constexpr (P1_IS_P) pc = PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN];
            else pc = PAIR90_IDX[p1][p2];
        } else {
            int i1 = P1_IS_P ? (p1 - WP_MIN) : p1;
            int i2 = P2_IS_P ? (p2 - WP_MIN) : p2;
            pc = uint64_t(i1) * P2_SQ + i2;
        }
        uint64_t local = (uint64_t(wk_id) * P_COUNT + pc) * S + bk;
        return uint64_t(turn) * HALF_N4 + local;
    }

    static inline void decode(uint64_t idx, int& wk, int& p1, int& p2, int& bk, int& turn) {
        turn = (idx >= HALF_N4) ? 1 : 0;
        uint64_t l = idx - uint64_t(turn) * HALF_N4;
        bk = static_cast<int>(l % S); l /= S;
        uint64_t pc = l % P_COUNT; l /= P_COUNT;
        wk = HAS_Y_SYM ? QUAD_SQ[l] : HALF_SQ[l];
        if constexpr (SAME_PAIR) {
            if constexpr (P1_IS_P) { p1 = PAIR72_A[pc] + WP_MIN; p2 = PAIR72_B[pc] + WP_MIN; }
            else { p1 = PAIR90_A[pc]; p2 = PAIR90_B[pc]; }
        } else {
            p1 = static_cast<int>(pc / P2_SQ) + (P1_IS_P ? WP_MIN : 0);
            p2 = static_cast<int>(pc % P2_SQ) + (P2_IS_P ? WP_MIN : 0);
        }
    }

    static inline bool w_k_pow(int wk, int p1) { return ROYAL_A && !on_rank0(wk) && on_rank0(p1); }
    static inline bool w_q_pow(int wk, int p1) { return ROYAL_A && !on_rank0(p1) && on_rank0(wk); }

    static inline bool black_in_check(int wk, int p1, int p2, int bk) {
        if constexpr (ROYAL_A) {
            return piece_attacks(PT_K, WHITE, wk, bk, w_k_pow(wk, p1), p1, p2) ||
                   piece_attacks(PT_Q, WHITE, p1, bk, w_q_pow(wk, p1), wk, p2) ||
                   piece_attacks(PT_B, WHITE, p2, bk, false, wk, p1);
        }
        return K_ADJ[wk][bk] ||
               piece_attacks(PT_A, WHITE, p1, bk, false, wk, p2) ||
               piece_attacks(PT_B, WHITE, p2, bk, false, wk, p1);
    }

    struct Deps3v1 {
        std::shared_ptr<const MmtbTable> tb3_cap1; // TB3 for remaining P2 when P1 captured
        std::shared_ptr<const MmtbTable> tb3_cap2; // TB3 for remaining P1 when P2 captured
        std::shared_ptr<const MmtbTable> tb3_capQ; // TB3 for P2 when ROYAL_A WK captured -> remaining P1+P2? Impossible unless KQ+P! Wait: if P1=Q and BK captures WK, White still has Q+P2 (cannot capture WK cleanly without leaving KQ -> sole Q + P2!). Wait: look!
        std::shared_ptr<const MmtbTable> tb3v1_prom1[9]; // P1=P promoted (only in KPP_K)
        std::shared_ptr<const MmtbTable> tb3v1_prom2[9]; // P2=P promoted
    };

    //Wait!! Look at what happens if PT_A == PT_Q (`K + Q + B vs K`) and Black `BK` captures `WK` (`bk -> wk`)!
    //White STILL HAS `Q` (unpowered, 1 royal left!) AND `B` (`P2`) -> That's `K + B vs K` (`tb3_capQ`: remaining `Q` becomes lone `K` + `P2`, which is `PT_B`!)!!
    //Because an unpowered sole Queen moves IDENTICALLY to a sole King (`K`!), `Q + B vs K` == `K + B vs K` (`tb3_cap1 = TB3(PT_B)`)!!
    Deps3v1 load_deps() {
        Deps3v1 d;
        d.tb3_cap1 = cache.get(tb_filename(true, false, PT_B, PT_NONE)); // if P1 captured (or WK captured when A==Q), remaining P2 + royal
        d.tb3_cap2 = (PT_A == PT_B) ? d.tb3_cap1 : cache.get(tb_filename(true, false, PT_A, PT_NONE)); // if P2 captured, remaining royal + P1
        if constexpr (P1_IS_P) {
            for (PieceType pt2 : FINAL_PROM_TYPES) {
                PieceType x = std::min(pt2, PT_B), y = std::max(pt2, PT_B);
                d.tb3v1_prom1[pt2] = cache.get(tb_filename(false, true, x, y));
            }
        }
        if constexpr (P2_IS_P) {
            for (PieceType pt2 : FINAL_PROM_TYPES) {
                PieceType x = std::min(PT_A, pt2), y = std::max(PT_A, pt2);
                d.tb3v1_prom2[pt2] = cache.get(tb_filename(false, true, x, y));
            }
        }
        return d;
    }

    static inline std::pair<int8_t, int16_t> probe_prom3v1(const MmtbTable& tb, PieceType a, PieceType b,
                                                           int wk, int pa, int pb, int bk, int turn) {
        if (a <= b) return tb.lookup_3v1(wk, pa, pb, bk, turn);
        return tb.lookup_3v1(wk, pb, pa, bk, turn);
    }

    void solve_and_save(const fs::path& out_path) {
        auto t0 = std::chrono::steady_clock::now();
        Deps3v1 deps = load_deps();
        std::vector<uint8_t> deg(N4, 0);
        std::vector<int16_t> max_loss_d(N4, 0);
        std::vector<std::vector<uint64_t>> loss_b(256), win_b(256), cap_win_b(256);

        uint8_t mv[32];
        for (uint64_t s_idx = 0; s_idx < HALF_N4; ++s_idx) {
            int wk, p1, p2, bk, dummy;
            decode(s_idx, wk, p1, p2, bk, dummy);
            if (wk == p1 || wk == p2 || wk == bk || p1 == p2 || p1 == bk || p2 == bk) continue;
            if (!ROYAL_A && K_ADJ[wk][bk]) continue;

            // --- Init BLACK (turn = 1) ---
            uint64_t b_idx = s_idx + HALF_N4;
            res[b_idx] = DRAW;
            {
                uint8_t nc_deg = 0;
                bool has_win_cap = false, has_draw_cap = false;
                int16_t min_win_cap = 30000, max_loss_cap = -1;

                auto cap_out = [&](std::pair<int8_t, int16_t> pr) {
                    int8_t r = static_cast<int8_t>(-pr.first);
                    int16_t d = pr.second;
                    if (r == WIN) {
                        has_win_cap = true;
                        if (d + 1 < min_win_cap) min_win_cap = static_cast<int16_t>(d + 1);
                    } else if (r == DRAW) {
                        has_draw_cap = true;
                    } else {
                        if (d + 1 > max_loss_cap) max_loss_cap = static_cast<int16_t>(d + 1);
                    }
                };

                for (int k = 0; k < K_NEI[bk].n; ++k) {
                    int nbk = K_NEI[bk].sq[k];
                    if (!ROYAL_A && K_ADJ[wk][nbk]) continue;
                    if constexpr (ROYAL_A) {
                        if (nbk == wk) {
                            // BK captures WK -> White left with sole unpowered Q (p1) + P2 (p2), which is K + PT_B vs K!
                            // Legal iff neither Q (1-step K_ADJ) nor P2 defends WK (nbk).
                            if (!K_ADJ[p1][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, p1)) {
                                cap_out(deps.tb3_cap1->lookup_tb3(p1, p2, nbk, STRONG));
                            }
                            continue;
                        }
                        if (nbk == p1) {
                            // BK captures WQ -> White left with unpowered K (wk) + P2 (p2)
                            if (!K_ADJ[wk][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                cap_out(deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG));
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            // BK captures P2 -> White left with Dual Royal K+Q (wk, p1)
                            if (!piece_attacks(PT_K, WHITE, wk, nbk, w_k_pow(wk, p1), p1) &&
                                !piece_attacks(PT_Q, WHITE, p1, nbk, w_q_pow(wk, p1), wk)) {
                                cap_out(deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG));
                            }
                            continue;
                        }
                    } else {
                        if (nbk == p1) {
                            if (!piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                cap_out(deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG));
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_A, WHITE, p1, nbk, false, wk)) {
                                cap_out(deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG));
                            }
                            continue;
                        }
                    }
                    if (!black_in_check(wk, p1, p2, nbk)) ++nc_deg;
                }

                if (has_win_cap || has_draw_cap) {
                    deg[b_idx] = static_cast<uint8_t>(nc_deg + 1);
                    if (has_win_cap) {
                        if (size_t(min_win_cap + 2) >= cap_win_b.size()) cap_win_b.resize(min_win_cap + 64);
                        cap_win_b[min_win_cap].push_back(b_idx);
                    }
                } else if (nc_deg == 0) {
                    int16_t fd = (max_loss_cap >= 0) ? max_loss_cap : 0;
                    if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                    res[b_idx] = LOSS;
                    dist[b_idx] = fd;
                    loss_b[fd].push_back(b_idx);
                } else {
                    deg[b_idx] = nc_deg;
                    max_loss_d[b_idx] = (max_loss_cap >= 0) ? max_loss_cap : 0;
                }
            }

            // --- Init WHITE (turn = 0) ---
            if (!black_in_check(wk, p1, p2, bk)) {
                res[s_idx] = DRAW;
                uint8_t nc_deg = 0;
                bool has_win_cap = false, has_draw_cap = false;
                int16_t min_win_cap = 30000, max_loss_cap = -1;
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);

                auto cap_out = [&](std::pair<int8_t, int16_t> pr) {
                    int8_t r = static_cast<int8_t>(-pr.first);
                    int16_t d = pr.second;
                    if (r == WIN) {
                        has_win_cap = true;
                        if (d + 1 < min_win_cap) min_win_cap = static_cast<int16_t>(d + 1);
                    } else if (r == DRAW) {
                        has_draw_cap = true;
                    } else {
                        if (d + 1 > max_loss_cap) max_loss_cap = static_cast<int16_t>(d + 1);
                    }
                };

                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, bk, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    if (ROYAL_A || !K_ADJ[mv[k]][bk]) ++nc_deg;
                }

                // P1
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p1, WHITE, wk, p2, bk, mid_atk, mv, cnt);
                    nc_deg = static_cast<uint8_t>(nc_deg + cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np1 = mv[k];
                        if (!in_enemy_terr(np1, WHITE)) continue;
                        if (on_rank9(np1)) {
                            for (PieceType pt2 : FINAL_PROM_TYPES) {
                                cap_out(probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK));
                            }
                        } else {
                            for (PieceType pt2 : TERR_PROM_TYPES) {
                                cap_out(probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK));
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, p1, wqp, wk, p2, bk, mv, cnt);
                    nc_deg = static_cast<uint8_t>(nc_deg + cnt);
                }

                // P2
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p2, WHITE, wk, p1, bk, mid_atk, mv, cnt);
                    nc_deg = static_cast<uint8_t>(nc_deg + cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np2 = mv[k];
                        if (!in_enemy_terr(np2, WHITE)) continue;
                        if (on_rank9(np2)) {
                            for (PieceType pt2 : FINAL_PROM_TYPES) {
                                cap_out(probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK));
                            }
                        } else {
                            for (PieceType pt2 : TERR_PROM_TYPES) {
                                cap_out(probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK));
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, p2, false, wk, p1, bk, mv, cnt);
                    nc_deg = static_cast<uint8_t>(nc_deg + cnt);
                }

                if (has_win_cap || has_draw_cap) {
                    deg[s_idx] = static_cast<uint8_t>(nc_deg + 1);
                    if (has_win_cap) {
                        if (size_t(min_win_cap + 2) >= cap_win_b.size()) cap_win_b.resize(min_win_cap + 64);
                        cap_win_b[min_win_cap].push_back(s_idx);
                    }
                } else if (nc_deg == 0) {
                    int16_t fd = (max_loss_cap >= 0) ? max_loss_cap : 0;
                    if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                    res[s_idx] = LOSS;
                    dist[s_idx] = fd;
                    loss_b[fd].push_back(s_idx);
                } else {
                    deg[s_idx] = nc_deg;
                    max_loss_d[s_idx] = (max_loss_cap >= 0) ? max_loss_cap : 0;
                }
            }
        }

        auto emit_white_preds = [&](int wk, int p1, int p2, int bk, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);

            if constexpr (ROYAL_A) {
                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (wkp && on_rank0(old_wk) && !K_ADJ[wk][old_wk]) continue;
                    fn(encode(old_wk, p1, p2, bk, WHITE));
                }
                if (on_rank0(wk) && on_rank0(p1)) {
                    gen_quiet_nonpawn(PT_K, wk, true, p1, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (!on_rank0(old_wk) && !K_ADJ[wk][old_wk]) fn(encode(old_wk, p1, p2, bk, WHITE));
                    }
                }
                if ((wk % COLS) <= 3) {
                    int uf_wk = FLIP_X[wk], uf_p1 = FLIP_X[p1], uf_p2 = FLIP_X[p2], uf_bk = FLIP_X[bk];
                    bool uf_kp = w_k_pow(uf_wk, uf_p1);
                    gen_quiet_nonpawn(PT_K, uf_wk, uf_kp, uf_p1, uf_p2, uf_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (uf_kp && on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) continue;
                        fn(encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                    }
                    if (on_rank0(uf_wk) && on_rank0(uf_p1)) {
                        gen_quiet_nonpawn(PT_K, uf_wk, true, uf_p1, uf_p2, uf_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) fn(encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                        }
                    }
                }
                gen_quiet_nonpawn(PT_Q, p1, wqp, wk, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_p1 = mv2[k];
                    if (wqp && on_rank0(old_p1) && !K_ADJ[p1][old_p1]) continue;
                    fn(encode(wk, old_p1, p2, bk, WHITE));
                }
                if (on_rank0(p1) && on_rank0(wk)) {
                    gen_quiet_nonpawn(PT_Q, p1, true, wk, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_p1 = mv2[k];
                        if (!on_rank0(old_p1) && !K_ADJ[p1][old_p1]) fn(encode(wk, old_p1, p2, bk, WHITE));
                    }
                }
            } else {
                gen_quiet_nonpawn(PT_K, wk, false, p1, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (HAS_Y_SYM && (old_wk / COLS) >= HALF_ROWS) continue;
                    fn(encode(old_wk, p1, p2, bk, WHITE));
                }
                if ((wk % COLS) == 3) {
                    int uf_wk = FLIP_X[wk], uf_p1 = FLIP_X[p1], uf_p2 = FLIP_X[p2], uf_bk = FLIP_X[bk];
                    gen_quiet_nonpawn(PT_K, uf_wk, false, uf_p1, uf_p2, uf_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) == 4 && (!HAS_Y_SYM || (old_wk / COLS) < HALF_ROWS)) {
                            fn(encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                        }
                    }
                }
                if constexpr (HAS_Y_SYM) {
                    if ((wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[wk], uf_p1 = FLIP_Y[p1], uf_p2 = FLIP_Y[p2], uf_bk = FLIP_Y[bk];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_p1, uf_p2, uf_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk / COLS) == 4 && (old_wk % COLS) < HALF_COLS) {
                                fn(encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                            }
                        }
                    }
                    if ((wk % COLS) == 3 && (wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[FLIP_X[wk]], uf_p1 = FLIP_Y[FLIP_X[p1]];
                        int uf_p2 = FLIP_Y[FLIP_X[p2]], uf_bk = FLIP_Y[FLIP_X[bk]];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_p1, uf_p2, uf_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) == 4 && (old_wk / COLS) == 4) {
                                fn(encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                            }
                        }
                    }
                }
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_push_preds(p1, WHITE, WP_MIN, WP_MAX, wk, p2, bk, mid_atk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, mv2[k], p2, bk, WHITE));
                } else {
                    gen_quiet_nonpawn(PT_A, p1, false, wk, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(encode(wk, mv2[k], p2, bk, WHITE));
                }
            }

            if constexpr (P2_IS_P) {
                auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                gen_pawn_push_preds(p2, WHITE, WP_MIN, WP_MAX, wk, p1, bk, mid_atk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(encode(wk, p1, mv2[k], bk, WHITE));
            } else {
                gen_quiet_nonpawn(PT_B, p2, false, wk, p1, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(encode(wk, p1, mv2[k], bk, WHITE));
            }
        };

        for (size_t d = 0; d < loss_b.size() || d < win_b.size() || d < cap_win_b.size(); ++d) {
            if (d < loss_b.size() && !loss_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= win_b.size()) win_b.resize(nd + 64);
                for (uint64_t child : loss_b[d]) {
                    int wk, p1, p2, bk, turn;
                    decode(child, wk, p1, p2, bk, turn);
                    auto mark_win = [&](uint64_t pre) {
                        if (res[pre] == DRAW) {
                            res[pre] = WIN;
                            dist[pre] = nd;
                            win_b[nd].push_back(pre);
                        }
                    };
                    if (turn == BLACK) emit_white_preds(wk, p1, p2, bk, mark_win);
                    else {
                        for (int k = 0; k < K_NEI[bk].n; ++k) {
                            int old_bk = K_NEI[bk].sq[k];
                            if (old_bk == wk || old_bk == p1 || old_bk == p2) continue;
                            mark_win(encode(wk, p1, p2, old_bk, BLACK));
                        }
                    }
                }
                std::vector<uint64_t>().swap(loss_b[d]);
            }

            auto proc_win = [&](uint64_t child, int16_t nd) {
                int wk, p1, p2, bk, turn;
                decode(child, wk, p1, p2, bk, turn);
                auto dec_pre = [&](uint64_t pre) {
                    if (res[pre] != DRAW) return;
                    if (nd > max_loss_d[pre]) max_loss_d[pre] = nd;
                    if (--deg[pre] == 0) {
                        int16_t fd = max_loss_d[pre];
                        if (size_t(fd + 2) >= loss_b.size()) loss_b.resize(fd + 64);
                        res[pre] = LOSS;
                        dist[pre] = fd;
                        loss_b[fd].push_back(pre);
                    }
                };
                if (turn == BLACK) emit_white_preds(wk, p1, p2, bk, dec_pre);
                else {
                    for (int k = 0; k < K_NEI[bk].n; ++k) {
                        int old_bk = K_NEI[bk].sq[k];
                        if (old_bk == wk || old_bk == p1 || old_bk == p2) continue;
                        dec_pre(encode(wk, p1, p2, old_bk, BLACK));
                    }
                }
            };

            if (d < cap_win_b.size() && !cap_win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                for (uint64_t child : cap_win_b[d]) {
                    if (res[child] == DRAW) {
                        res[child] = WIN;
                        dist[child] = static_cast<int16_t>(d);
                        proc_win(child, nd);
                    }
                }
                std::vector<uint64_t>().swap(cap_win_b[d]);
            }
            if (d < win_b.size() && !win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                for (uint64_t child : win_b[d]) proc_win(child, nd);
                std::vector<uint64_t>().swap(win_b[d]);
            }
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();
        verify(deps);
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        uint32_t flags = FLAG_IS_3V1;
        if constexpr (HAS_Y_SYM) flags |= FLAG_HAS_Y_SYM;
        if constexpr (SAME_PAIR) flags |= FLAG_SAME_PAIR;
        MmtbTable::save(out_path, flags, PT_A, PT_B, WK_COUNT, P1_SQ, P2_SQ, N4, res, dist);
        std::printf("[3v1] %s VERIFIED OK (solve=%.2fs verify=%.2fs)\n", out_path.filename().string().c_str(), solve_s, ver_s);
        std::fflush(stdout);
    }

    void verify(const Deps3v1& deps) const {
        uint8_t mv[32];
        for (uint64_t i = 0; i < N4; ++i) {
            int8_t r = res[i];
            if (r == INVALID) continue;
            int wk, p1, p2, bk, turn;
            decode(i, wk, p1, p2, bk, turn);
            bool has_win = false, all_loss = true;
            int16_t min_w = 30000, max_l = -1;
            int total_deg = 0;

            auto consider = [&](int8_t cr, int16_t cd) {
                ++total_deg;
                if (cr == LOSS) {
                    has_win = true;
                    if (cd + 1 < min_w) min_w = static_cast<int16_t>(cd + 1);
                } else {
                    if (cr != WIN) all_loss = false;
                    if (cr == WIN && cd + 1 > max_l) max_l = static_cast<int16_t>(cd + 1);
                }
            };

            if (turn == WHITE) {
                bool wkp = w_k_pow(wk, p1), wqp = w_q_pow(wk, p1);
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, bk, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nwk = mv[k];
                    if (!ROYAL_A && K_ADJ[nwk][bk]) continue;
                    uint64_t j = encode(nwk, p1, p2, bk, BLACK);
                    if (res[j] == INVALID) std::abort();
                    consider(res[j], dist[j]);
                }
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p1, WHITE, wk, p2, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np1 = mv[k];
                        uint64_t j = encode(wk, np1, p2, bk, BLACK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                        if (in_enemy_terr(np1, WHITE)) {
                            if (on_rank9(np1)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) {
                                    auto pr = probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK);
                                    consider(pr.first, pr.second);
                                }
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) {
                                    auto pr = probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK);
                                    consider(pr.first, pr.second);
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, p1, wqp, wk, p2, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        uint64_t j = encode(wk, mv[k], p2, bk, BLACK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                    }
                }
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p2, WHITE, wk, p1, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np2 = mv[k];
                        uint64_t j = encode(wk, p1, np2, bk, BLACK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                        if (in_enemy_terr(np2, WHITE)) {
                            if (on_rank9(np2)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) {
                                    auto pr = probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK);
                                    consider(pr.first, pr.second);
                                }
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) {
                                    auto pr = probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK);
                                    consider(pr.first, pr.second);
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, p2, false, wk, p1, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        uint64_t j = encode(wk, p1, mv[k], bk, BLACK);
                        if (res[j] == INVALID) std::abort();
                        consider(res[j], dist[j]);
                    }
                }
            } else {
                for (int k = 0; k < K_NEI[bk].n; ++k) {
                    int nbk = K_NEI[bk].sq[k];
                    if (!ROYAL_A && K_ADJ[wk][nbk]) continue;
                    if constexpr (ROYAL_A) {
                        if (nbk == wk) {
                            if (!K_ADJ[p1][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, p1)) {
                                auto pr = deps.tb3_cap1->lookup_tb3(p1, p2, nbk, STRONG);
                                consider(pr.first, pr.second);
                            }
                            continue;
                        }
                        if (nbk == p1) {
                            if (!K_ADJ[wk][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                auto pr = deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG);
                                consider(pr.first, pr.second);
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_K, WHITE, wk, nbk, w_k_pow(wk, p1), p1) &&
                                !piece_attacks(PT_Q, WHITE, p1, nbk, w_q_pow(wk, p1), wk)) {
                                auto pr = deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG);
                                consider(pr.first, pr.second);
                            }
                            continue;
                        }
                    } else {
                        if (nbk == p1) {
                            if (!piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                auto pr = deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG);
                                consider(pr.first, pr.second);
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_A, WHITE, p1, nbk, false, wk)) {
                                auto pr = deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG);
                                consider(pr.first, pr.second);
                            }
                            continue;
                        }
                    }
                    if (black_in_check(wk, p1, p2, nbk)) continue;
                    uint64_t j = encode(wk, p1, p2, nbk, WHITE);
                    if (res[j] == INVALID) std::abort();
                    consider(res[j], dist[j]);
                }
            }

            int8_t exp_r = has_win ? WIN : (all_loss ? LOSS : DRAW);
            int16_t exp_d = has_win ? min_w : (all_loss ? (total_deg == 0 ? 0 : max_l) : -1);
            if (r != exp_r || dist[i] != exp_d) {
                std::fprintf(stderr, "3v1 VERIFY FAIL A=%d B=%d (%d,%d,%d,%d,t=%d) got=(%d,%d) exp=(%d,%d)\n",
                             (int)PT_A, (int)PT_B, wk, p1, p2, bk, turn, r, dist[i], exp_r, exp_d);
                std::abort();
            }
        }
    }
};

// =========================================================================
// Exact DTZ Solvers (KP_K, 36x 2v2, 35x 3v1)
// =========================================================================
struct TB3P_DtzSolver {
    static constexpr uint64_t HALF_N3 = uint64_t(S) * S * S;
    static constexpr uint64_t N3 = 2ULL * HALF_N3;

    TBCache& cache;
    std::vector<int8_t> wdl;
    std::vector<int16_t> dtm;
    std::vector<int16_t> dtz;

    explicit TB3P_DtzSolver(TBCache& c) : cache(c), wdl(N3, INVALID), dtm(N3, -1), dtz(N3, -1) {}

    static inline bool weak_in_check(int sk, int sp, int wk) {
        return K_ADJ[sk][wk] || piece_attacks(PT_P, WHITE, sp, wk, false, sk);
    }

    void solve_and_save(const fs::path& dir, const fs::path& out_path) {
        auto t0 = std::chrono::steady_clock::now();
        {
            MmtbTable self_tb;
            self_tb.load_full(dir / tb_filename(true, false, PT_P, PT_NONE));
            for (int sk = 0; sk < S; ++sk) {
                for (int sp = 0; sp < S; ++sp) {
                    if (sk == sp) continue;
                    for (int wk = 0; wk < S; ++wk) {
                        if (wk == sk || wk == sp || K_ADJ[sk][wk]) continue;
                        uint64_t b = TB3Solver::enc3(sk, sp, wk, WEAK);
                        auto pb = self_tb.lookup_tb3(sk, sp, wk, WEAK);
                        wdl[b] = pb.first; dtm[b] = pb.second;
                        if (!weak_in_check(sk, sp, wk)) {
                            uint64_t s = TB3Solver::enc3(sk, sp, wk, STRONG);
                            auto ps = self_tb.lookup_tb3(sk, sp, wk, STRONG);
                            wdl[s] = ps.first; dtm[s] = ps.second;
                        }
                    }
                }
            }
        }

        std::shared_ptr<const MmtbTable> prom_tbs[9];
        for (PieceType pt2 : FINAL_PROM_TYPES) {
            prom_tbs[pt2] = cache.get(tb_filename(true, false, pt2, PT_NONE));
        }

        std::vector<uint8_t> deg(N3, 0);
        std::vector<std::vector<uint64_t>> win_b(256), loss_b(256);
        uint8_t mv[32];

        for (int sk = 0; sk < S; ++sk) {
            for (int sp = 0; sp < S; ++sp) {
                if (sk == sp) continue;
                for (int wk = 0; wk < S; ++wk) {
                    if (wk == sk || wk == sp || K_ADJ[sk][wk]) continue;

                    uint64_t b = TB3Solver::enc3(sk, sp, wk, WEAK);
                    if (wdl[b] == LOSS) {
                        uint8_t nc_deg = 0;
                        for (int k = 0; k < K_NEI[wk].n; ++k) {
                            int nwk = K_NEI[wk].sq[k];
                            if (nwk == sk || nwk == sp) continue;
                            if (!weak_in_check(sk, sp, nwk)) ++nc_deg;
                        }
                        if (nc_deg == 0) {
                            dtz[b] = 0;
                            loss_b[0].push_back(b);
                        } else {
                            deg[b] = nc_deg;
                        }
                    }

                    uint64_t s = TB3Solver::enc3(sk, sp, wk, STRONG);
                    if (wdl[s] == WIN || wdl[s] == LOSS) {
                        uint8_t nc_deg = 0;
                        bool zeroing_win = false, has_zeroing = false;
                        int cnt = 0;
                        gen_quiet_nonpawn(PT_K, sk, false, sp, wk, -1, mv, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            if (!K_ADJ[mv[k]][wk]) ++nc_deg;
                        }
                        auto mid_atk = [&](int f1) { return K_ADJ[wk][f1]; };
                        gen_pawn_pushes(sp, WHITE, sk, wk, -1, mid_atk, mv, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int nsp = mv[k];
                            has_zeroing = true;
                            if (wdl[TB3Solver::enc3(sk, nsp, wk, WEAK)] == LOSS) zeroing_win = true;
                            if (in_enemy_terr(nsp, WHITE)) {
                                if (on_rank9(nsp)) {
                                    for (PieceType pt2 : FINAL_PROM_TYPES) {
                                        if (prom_tbs[pt2]->lookup_tb3(sk, nsp, wk, WEAK).first == LOSS) zeroing_win = true;
                                    }
                                } else {
                                    for (PieceType pt2 : TERR_PROM_TYPES) {
                                        if (prom_tbs[pt2]->lookup_tb3(sk, nsp, wk, WEAK).first == LOSS) zeroing_win = true;
                                    }
                                }
                            }
                        }
                        if (wdl[s] == WIN) {
                            if (zeroing_win) {
                                dtz[s] = 1;
                                win_b[1].push_back(s);
                            }
                        } else {
                            if (nc_deg == 0) {
                                int16_t fd = has_zeroing ? 1 : 0;
                                dtz[s] = fd;
                                loss_b[fd].push_back(s);
                            } else {
                                deg[s] = nc_deg;
                            }
                        }
                    }
                }
            }
        }

        auto emit_nq_preds = [&](uint64_t child, auto&& fn) {
            int sk, sp, wk, turn;
            TB3Solver::dec3(child, sk, sp, wk, turn);
            uint8_t mv2[32];
            int cnt = 0;
            if (turn == WEAK) {
                gen_quiet_nonpawn(PT_K, sk, false, sp, wk, -1, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(TB3Solver::enc3(mv2[k], sp, wk, STRONG));
            } else {
                for (int k = 0; k < K_NEI[wk].n; ++k) fn(TB3Solver::enc3(sk, sp, K_NEI[wk].sq[k], WEAK));
            }
        };

        for (size_t d = 0; d < loss_b.size() || d < win_b.size(); ++d) {
            if (d < loss_b.size() && !loss_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= win_b.size()) win_b.resize(nd + 64);
                for (uint64_t child : loss_b[d]) {
                    emit_nq_preds(child, [&](uint64_t pre) {
                        if (wdl[pre] == WIN && dtz[pre] == -1) {
                            dtz[pre] = nd;
                            win_b[nd].push_back(pre);
                        }
                    });
                }
                std::vector<uint64_t>().swap(loss_b[d]);
            }
            if (d < win_b.size() && !win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= loss_b.size()) loss_b.resize(nd + 64);
                for (uint64_t child : win_b[d]) {
                    emit_nq_preds(child, [&](uint64_t pre) {
                        if (wdl[pre] == LOSS && dtz[pre] == -1 && --deg[pre] == 0) {
                            dtz[pre] = nd;
                            loss_b[nd].push_back(pre);
                        }
                    });
                }
                std::vector<uint64_t>().swap(win_b[d]);
            }
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();
        int max_dtz = 0;
        int64_t gt150 = 0;
        verify_dtz(prom_tbs, max_dtz, gt150);
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        MmtbTable::save_dtz(out_path, FLAG_IS_3PC, PT_P, PT_NONE, S, S, 0, N3, wdl, dtz);
        std::printf("[DTZ 3pc] %s OK (solve=%.2fs verify=%.2fs max_dtz=%d gt150=%lld)\n",
                    out_path.filename().string().c_str(), solve_s, ver_s, max_dtz, (long long)gt150);
        std::fflush(stdout);
    }

    void verify_dtz(const std::shared_ptr<const MmtbTable> prom_tbs[9], int& max_dtz, int64_t& gt150) const {
        uint8_t mv[32];
        for (uint64_t i = 0; i < N3; ++i) {
            int8_t r = wdl[i];
            if (r == INVALID) continue;
            if (r == DRAW) {
                if (dtz[i] != -1) { std::fprintf(stderr, "KP_K DTZ DRAW != -1\n"); std::abort(); }
                continue;
            }
            if (dtz[i] > max_dtz) max_dtz = dtz[i];
            if (dtz[i] > 150) ++gt150;

            int sk, sp, wk, turn;
            TB3Solver::dec3(i, sk, sp, wk, turn);
            int16_t min_w = 30000, max_l = -1;
            int total_deg = 0;
            auto consider = [&](bool zeroing, int8_t cr, int16_t cz) {
                ++total_deg;
                int16_t val = zeroing ? 1 : static_cast<int16_t>(cz + 1);
                if (r == WIN) {
                    if (cr == LOSS && val < min_w) min_w = val;
                } else {
                    if (cr != WIN) { std::fprintf(stderr, "KP_K DTZ LOSS child not WIN\n"); std::abort(); }
                    if (val > max_l) max_l = val;
                }
            };

            if (turn == STRONG) {
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, sk, false, sp, wk, -1, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nsk = mv[k];
                    if (K_ADJ[nsk][wk]) continue;
                    uint64_t j = TB3Solver::enc3(nsk, sp, wk, WEAK);
                    consider(false, wdl[j], dtz[j]);
                }
                auto mid_atk = [&](int f1) { return K_ADJ[wk][f1]; };
                gen_pawn_pushes(sp, WHITE, sk, wk, -1, mid_atk, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nsp = mv[k];
                    uint64_t j = TB3Solver::enc3(sk, nsp, wk, WEAK);
                    consider(true, wdl[j], 0);
                    if (in_enemy_terr(nsp, WHITE)) {
                        if (on_rank9(nsp)) {
                            for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, prom_tbs[pt2]->lookup_tb3(sk, nsp, wk, WEAK).first, 0);
                        } else {
                            for (PieceType pt2 : TERR_PROM_TYPES) consider(true, prom_tbs[pt2]->lookup_tb3(sk, nsp, wk, WEAK).first, 0);
                        }
                    }
                }
            } else {
                for (int k = 0; k < K_NEI[wk].n; ++k) {
                    int nwk = K_NEI[wk].sq[k];
                    if (nwk == sk) continue;
                    if (nwk == sp) {
                        if (!K_ADJ[sk][nwk]) consider(true, DRAW, 0);
                        continue;
                    }
                    if (weak_in_check(sk, sp, nwk)) continue;
                    uint64_t j = TB3Solver::enc3(sk, sp, nwk, STRONG);
                    consider(false, wdl[j], dtz[j]);
                }
            }

            int16_t exp_z = (r == WIN) ? min_w : (total_deg == 0 ? 0 : max_l);
            if (dtz[i] != exp_z || dtz[i] < (r == WIN ? 1 : 0) || dtz[i] > dtm[i]) {
                std::fprintf(stderr, "KP_K DTZ VERIFY FAIL (%d,%d,%d,t=%d) wdl=%d dtm=%d dtz=%d exp=%d\n",
                             sk, sp, wk, turn, r, dtm[i], dtz[i], exp_z);
                std::abort();
            }
        }
    }
};

template <PieceType PT_A, PieceType PT_B>
struct Solver2v2Dtz {
    using Base = Solver2v2<PT_A, PT_B>;
    static constexpr bool ROYAL_A = Base::ROYAL_A;
    static constexpr bool ROYAL_B = Base::ROYAL_B;
    static constexpr bool P1_IS_P = Base::P1_IS_P;
    static constexpr bool P2_IS_P = Base::P2_IS_P;
    static constexpr bool HAS_Y_SYM = Base::HAS_Y_SYM;
    static constexpr int WK_COUNT = Base::WK_COUNT;
    static constexpr int P1_SQ = Base::P1_SQ;
    static constexpr int P2_SQ = Base::P2_SQ;
    static constexpr uint64_t HALF_N4 = Base::HALF_N4;
    static constexpr uint64_t N4 = Base::N4;

    TBCache& cache;
    std::vector<int8_t> wdl;
    std::vector<int16_t> dtm;
    std::vector<int16_t> dtz;

    explicit Solver2v2Dtz(TBCache& c) : cache(c), wdl(N4, INVALID), dtm(N4, -1), dtz(N4, -1) {}

    void solve_and_save(const fs::path& dir, const fs::path& out_path) {
        auto t0 = std::chrono::steady_clock::now();
        {
            MmtbTable self_tb;
            self_tb.load_full(dir / tb_filename(false, false, PT_A, PT_B));
            for (uint64_t s_idx = 0; s_idx < HALF_N4; ++s_idx) {
                int wk, wa, bk, bb, dummy;
                Base::decode(s_idx, wk, wa, bk, bb, dummy);
                if (wk == wa || wk == bk || wk == bb || wa == bk || wa == bb || bk == bb) continue;
                if (ROYAL_B || !Base::black_in_check(wk, wa, bk, bb)) {
                    auto pr = self_tb.lookup_2v2(wk, wa, bk, bb, WHITE);
                    wdl[s_idx] = pr.first; dtm[s_idx] = pr.second;
                }
                uint64_t b_idx = s_idx + HALF_N4;
                if (ROYAL_A || !Base::white_in_check(wk, wa, bk, bb)) {
                    auto pr = self_tb.lookup_2v2(wk, wa, bk, bb, BLACK);
                    wdl[b_idx] = pr.first; dtm[b_idx] = pr.second;
                }
            }
        }

        typename Base::Deps2v2 deps = Base(cache).load_deps();
        std::vector<uint8_t> deg(N4, 0);
        std::vector<std::vector<uint64_t>> win_b(256), loss_b(256);
        uint8_t mv[32];

        for (uint64_t s_idx = 0; s_idx < HALF_N4; ++s_idx) {
            int wk, wa, bk, bb, dummy;
            Base::decode(s_idx, wk, wa, bk, bb, dummy);
            if (wk == wa || wk == bk || wk == bb || wa == bk || wa == bb || bk == bb) continue;

            // --- Init WHITE (turn = 0) ---
            if (wdl[s_idx] == WIN || wdl[s_idx] == LOSS) {
                uint8_t nc_deg = 0;
                bool zeroing_win = false, has_zeroing = false;
                bool wkp = Base::w_k_pow(wk, wa), wqp = Base::w_q_pow(wk, wa);

                auto z_out = [&](std::pair<int8_t, int16_t> pr) {
                    has_zeroing = true;
                    if (pr.first == LOSS) zeroing_win = true;
                };

                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, wa, bk, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    if (ROYAL_A || !Base::white_in_check(mv[k], wa, bk, bb)) ++nc_deg;
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, WHITE, wk, bb, wkp, wa, bk, land)) {
                    bool ok = true;
                    if constexpr (!ROYAL_A) {
                        if constexpr (ROYAL_B) ok = false;
                        else ok = !K_ADJ[bk][land];
                    }
                    if (ok) z_out(Base::probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bk, WEAK));
                }
                if constexpr (ROYAL_B) {
                    if (piece_capture_dest(PT_K, WHITE, wk, bk, wkp, wa, bb, land)) {
                        z_out(Base::probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bb, WEAK));
                    }
                }

                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) {
                        return K_ADJ[bk][f1] || piece_attacks(PT_B, BLACK, bb, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(wa, WHITE, wk, bk, bb, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nwa = mv[k];
                        if (Base::white_in_check(wk, nwa, bk, bb)) continue;
                        has_zeroing = true;
                        if (wdl[Base::encode(wk, nwa, bk, bb, BLACK)] == LOSS) zeroing_win = true;
                        if (in_enemy_terr(nwa, WHITE)) {
                            auto try_wprom = [&](PieceType pt2) {
                                z_out(Base::probe_canon_2v2(*deps.tb2_wprom[pt2], pt2, PT_B, wk, nwa, bk, bb, BLACK));
                            };
                            if (on_rank9(nwa)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) try_wprom(pt2);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) try_wprom(pt2);
                            }
                        }
                    }
                    int px = wa % COLS, py = wa / COLS;
                    if (py < ROWS - 1) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py + 1) * COLS + nx;
                            if (csq == bb && !K_ADJ[bk][wk]) {
                                z_out(Base::probe_canon_tb3(*deps.tb3_A, WHITE, wk, csq, bk, WEAK));
                                if (in_enemy_terr(csq, WHITE)) {
                                    auto try_wcap_prom = [&](PieceType pt2) {
                                        z_out(Base::probe_canon_tb3(*deps.tb3_prom[pt2], WHITE, wk, csq, bk, WEAK));
                                    };
                                    if (on_rank9(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) try_wcap_prom(pt2);
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) try_wcap_prom(pt2);
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, wa, wqp, wk, bk, bb, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        if (ROYAL_A || !Base::white_in_check(wk, mv[k], bk, bb)) ++nc_deg;
                    }
                    if (piece_capture_dest(PT_A, WHITE, wa, bb, wqp, wk, bk, land)) {
                        if (ROYAL_A || !K_ADJ[bk][wk]) {
                            z_out(Base::probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bk, WEAK));
                        }
                    }
                    if constexpr (ROYAL_B) {
                        if (piece_capture_dest(PT_A, WHITE, wa, bk, wqp, wk, bb, land)) {
                            z_out(Base::probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bb, WEAK));
                        }
                    }
                }

                if (wdl[s_idx] == WIN) {
                    if (zeroing_win) {
                        dtz[s_idx] = 1;
                        win_b[1].push_back(s_idx);
                    }
                } else {
                    if (nc_deg == 0) {
                        int16_t fd = has_zeroing ? 1 : 0;
                        dtz[s_idx] = fd;
                        loss_b[fd].push_back(s_idx);
                    } else {
                        deg[s_idx] = nc_deg;
                    }
                }
            }

            // --- Init BLACK (turn = 1) ---
            uint64_t b_idx = s_idx + HALF_N4;
            if (wdl[b_idx] == WIN || wdl[b_idx] == LOSS) {
                uint8_t nc_deg = 0;
                bool zeroing_win = false, has_zeroing = false;
                bool bkp = Base::b_k_pow(bk, bb), bqp = Base::b_q_pow(bk, bb);
                bool wkp = Base::w_k_pow(wk, wa), wqp = Base::w_q_pow(wk, wa);

                auto z_out = [&](std::pair<int8_t, int16_t> pr) {
                    has_zeroing = true;
                    if (pr.first == LOSS) zeroing_win = true;
                };

                int cnt = 0;
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, wa, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    if (ROYAL_B || !Base::black_in_check(wk, wa, mv[k], bb)) ++nc_deg;
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, BLACK, bk, wa, bkp, wk, bb, land)) {
                    if (ROYAL_B || !K_ADJ[wk][land]) {
                        z_out(Base::probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wk, STRONG));
                    }
                }
                if constexpr (ROYAL_A) {
                    if (piece_capture_dest(PT_K, BLACK, bk, wk, bkp, wa, bb, land)) {
                        if (ROYAL_B || !K_ADJ[wa][land]) {
                            z_out(Base::probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wa, STRONG));
                        }
                    }
                }

                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) {
                        if constexpr (ROYAL_A) {
                            return piece_attacks(PT_K, WHITE, wk, f1, wkp, wa, bk) ||
                                   piece_attacks(PT_Q, WHITE, wa, f1, wqp, wk, bk);
                        }
                        return K_ADJ[wk][f1] || piece_attacks(PT_A, WHITE, wa, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(bb, BLACK, wk, wa, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nbb = mv[k];
                        if (Base::black_in_check(wk, wa, bk, nbb)) continue;
                        has_zeroing = true;
                        if (wdl[Base::encode(wk, wa, bk, nbb, WHITE)] == LOSS) zeroing_win = true;
                        if (in_enemy_terr(nbb, BLACK)) {
                            auto try_bprom = [&](PieceType pt2) {
                                z_out(Base::probe_canon_2v2(*deps.tb2_bprom[pt2], PT_A, pt2, wk, wa, bk, nbb, WHITE));
                            };
                            if (on_rank0(nbb)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) try_bprom(pt2);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) try_bprom(pt2);
                            }
                        }
                    }
                    int px = bb % COLS, py = bb / COLS;
                    if (py > 0) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py - 1) * COLS + nx;
                            if (csq == wa && !K_ADJ[wk][bk]) {
                                z_out(Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wk, STRONG));
                                if (in_enemy_terr(csq, BLACK)) {
                                    auto try_bcap_prom = [&](PieceType pt2) {
                                        z_out(Base::probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wk, STRONG));
                                    };
                                    if (on_rank0(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) try_bcap_prom(pt2);
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) try_bcap_prom(pt2);
                                    }
                                }
                            }
                            if constexpr (ROYAL_A) {
                                if (csq == wk && !K_ADJ[wa][bk]) {
                                    z_out(Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wa, STRONG));
                                    if (in_enemy_terr(csq, BLACK)) {
                                        auto try_bcap_prom2 = [&](PieceType pt2) {
                                            z_out(Base::probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wa, STRONG));
                                        };
                                        if (on_rank0(csq)) {
                                            for (PieceType pt2 : FINAL_PROM_TYPES) try_bcap_prom2(pt2);
                                        } else {
                                            for (PieceType pt2 : TERR_PROM_TYPES) try_bcap_prom2(pt2);
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, bb, bqp, wk, wa, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        if (ROYAL_B || !Base::black_in_check(wk, wa, bk, mv[k])) ++nc_deg;
                    }
                    if (piece_capture_dest(PT_B, BLACK, bb, wa, bqp, wk, bk, land)) {
                        if (ROYAL_B || !K_ADJ[wk][bk]) {
                            z_out(Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wk, STRONG));
                        }
                    }
                    if constexpr (ROYAL_A) {
                        if (piece_capture_dest(PT_B, BLACK, bb, wk, bqp, wa, bk, land)) {
                            if (ROYAL_B || !K_ADJ[wa][bk]) {
                                z_out(Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wa, STRONG));
                            }
                        }
                    }
                }

                if (wdl[b_idx] == WIN) {
                    if (zeroing_win) {
                        dtz[b_idx] = 1;
                        win_b[1].push_back(b_idx);
                    }
                } else {
                    if (nc_deg == 0) {
                        int16_t fd = has_zeroing ? 1 : 0;
                        dtz[b_idx] = fd;
                        loss_b[fd].push_back(b_idx);
                    } else {
                        deg[b_idx] = nc_deg;
                    }
                }
            }
        }

        // Predecessors by NON-ZEROING (quiet non-pawn) moves only!
        auto emit_white_nq_preds = [&](int wk, int wa, int bk, int bb, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            bool wkp = Base::w_k_pow(wk, wa), wqp = Base::w_q_pow(wk, wa);

            if constexpr (ROYAL_A) {
                gen_quiet_nonpawn(PT_K, wk, wkp, wa, bk, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (wkp && on_rank0(old_wk) && !K_ADJ[wk][old_wk]) continue;
                    fn(Base::encode(old_wk, wa, bk, bb, WHITE));
                }
                if (on_rank0(wk) && on_rank0(wa)) {
                    gen_quiet_nonpawn(PT_K, wk, true, wa, bk, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (!on_rank0(old_wk) && !K_ADJ[wk][old_wk]) fn(Base::encode(old_wk, wa, bk, bb, WHITE));
                    }
                }
                if ((wk % COLS) <= 3) {
                    int uf_wk = FLIP_X[wk], uf_wa = FLIP_X[wa], uf_bk = FLIP_X[bk], uf_bb = FLIP_X[bb];
                    bool uf_kp = Base::w_k_pow(uf_wk, uf_wa);
                    gen_quiet_nonpawn(PT_K, uf_wk, uf_kp, uf_wa, uf_bk, uf_bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (uf_kp && on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) continue;
                        fn(Base::encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                    }
                    if (on_rank0(uf_wk) && on_rank0(uf_wa)) {
                        gen_quiet_nonpawn(PT_K, uf_wk, true, uf_wa, uf_bk, uf_bb, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) fn(Base::encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                        }
                    }
                }
                gen_quiet_nonpawn(PT_Q, wa, wqp, wk, bk, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wa = mv2[k];
                    if (wqp && on_rank0(old_wa) && !K_ADJ[wa][old_wa]) continue;
                    fn(Base::encode(wk, old_wa, bk, bb, WHITE));
                }
                if (on_rank0(wa) && on_rank0(wk)) {
                    gen_quiet_nonpawn(PT_Q, wa, true, wk, bk, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wa = mv2[k];
                        if (!on_rank0(old_wa) && !K_ADJ[wa][old_wa]) fn(Base::encode(wk, old_wa, bk, bb, WHITE));
                    }
                }
            } else {
                gen_quiet_nonpawn(PT_K, wk, false, wa, bk, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (HAS_Y_SYM && (old_wk / COLS) >= HALF_ROWS) continue;
                    fn(Base::encode(old_wk, wa, bk, bb, WHITE));
                }
                if ((wk % COLS) == 3) {
                    int uf_wk = FLIP_X[wk], uf_wa = FLIP_X[wa], uf_bk = FLIP_X[bk], uf_bb = FLIP_X[bb];
                    gen_quiet_nonpawn(PT_K, uf_wk, false, uf_wa, uf_bk, uf_bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) == 4 && (!HAS_Y_SYM || (old_wk / COLS) < HALF_ROWS)) {
                            fn(Base::encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                        }
                    }
                }
                if constexpr (HAS_Y_SYM) {
                    if ((wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[wk], uf_wa = FLIP_Y[wa], uf_bk = FLIP_Y[bk], uf_bb = FLIP_Y[bb];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_wa, uf_bk, uf_bb, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk / COLS) == 4 && (old_wk % COLS) < HALF_COLS) {
                                fn(Base::encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                            }
                        }
                    }
                    if ((wk % COLS) == 3 && (wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[FLIP_X[wk]], uf_wa = FLIP_Y[FLIP_X[wa]];
                        int uf_bk = FLIP_Y[FLIP_X[bk]], uf_bb = FLIP_Y[FLIP_X[bb]];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_wa, uf_bk, uf_bb, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) == 4 && (old_wk / COLS) == 4) {
                                fn(Base::encode(old_wk, uf_wa, uf_bk, uf_bb, WHITE));
                            }
                        }
                    }
                }
                if constexpr (!P1_IS_P) {
                    gen_quiet_nonpawn(PT_A, wa, false, wk, bk, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(Base::encode(wk, mv2[k], bk, bb, WHITE));
                }
            }
        };

        auto emit_black_nq_preds = [&](int wk, int wa, int bk, int bb, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            bool bkp = Base::b_k_pow(bk, bb), bqp = Base::b_q_pow(bk, bb);

            if constexpr (ROYAL_B) {
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, wa, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_bk = mv2[k];
                    if (bkp && on_rank9(old_bk) && !K_ADJ[bk][old_bk]) continue;
                    fn(Base::encode(wk, wa, old_bk, bb, BLACK));
                }
                if (on_rank9(bk) && on_rank9(bb)) {
                    gen_quiet_nonpawn(PT_K, bk, true, wk, wa, bb, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_bk = mv2[k];
                        if (!on_rank9(old_bk) && !K_ADJ[bk][old_bk]) fn(Base::encode(wk, wa, old_bk, bb, BLACK));
                    }
                }
                gen_quiet_nonpawn(PT_Q, bb, bqp, wk, wa, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_bb = mv2[k];
                    if (bqp && on_rank9(old_bb) && !K_ADJ[bb][old_bb]) continue;
                    fn(Base::encode(wk, wa, bk, old_bb, BLACK));
                }
                if (on_rank9(bb) && on_rank9(bk)) {
                    gen_quiet_nonpawn(PT_Q, bb, true, wk, wa, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_bb = mv2[k];
                        if (!on_rank9(old_bb) && !K_ADJ[bb][old_bb]) fn(Base::encode(wk, wa, bk, old_bb, BLACK));
                    }
                }
            } else {
                gen_quiet_nonpawn(PT_K, bk, false, wk, wa, bb, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(Base::encode(wk, wa, mv2[k], bb, BLACK));
                if constexpr (!P2_IS_P) {
                    gen_quiet_nonpawn(PT_B, bb, false, wk, wa, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(Base::encode(wk, wa, bk, mv2[k], BLACK));
                }
            }
        };

        for (size_t d = 0; d < loss_b.size() || d < win_b.size(); ++d) {
            if (d < loss_b.size() && !loss_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= win_b.size()) win_b.resize(nd + 64);
                for (uint64_t child : loss_b[d]) {
                    int wk, wa, bk, bb, turn;
                    Base::decode(child, wk, wa, bk, bb, turn);
                    auto mark_win = [&](uint64_t pre) {
                        if (wdl[pre] == WIN && dtz[pre] == -1) {
                            dtz[pre] = nd;
                            win_b[nd].push_back(pre);
                        }
                    };
                    if (turn == BLACK) emit_white_nq_preds(wk, wa, bk, bb, mark_win);
                    else emit_black_nq_preds(wk, wa, bk, bb, mark_win);
                }
                std::vector<uint64_t>().swap(loss_b[d]);
            }
            if (d < win_b.size() && !win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= loss_b.size()) loss_b.resize(nd + 64);
                for (uint64_t child : win_b[d]) {
                    int wk, wa, bk, bb, turn;
                    Base::decode(child, wk, wa, bk, bb, turn);
                    auto dec_pre = [&](uint64_t pre) {
                        if (wdl[pre] == LOSS && dtz[pre] == -1 && --deg[pre] == 0) {
                            dtz[pre] = nd;
                            loss_b[nd].push_back(pre);
                        }
                    };
                    if (turn == BLACK) emit_white_nq_preds(wk, wa, bk, bb, dec_pre);
                    else emit_black_nq_preds(wk, wa, bk, bb, dec_pre);
                }
                std::vector<uint64_t>().swap(win_b[d]);
            }
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();
        int max_dtz = 0;
        int64_t gt150 = 0;
        verify_dtz(deps, max_dtz, gt150);
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        uint32_t flags = 0;
        if constexpr (HAS_Y_SYM) flags |= FLAG_HAS_Y_SYM;
        if constexpr (PT_A == PT_B) flags |= FLAG_HALF_TURN;
        uint64_t store_n = (PT_A == PT_B) ? HALF_N4 : N4;
        MmtbTable::save_dtz(out_path, flags, PT_A, PT_B, WK_COUNT, P1_SQ, P2_SQ, store_n, wdl, dtz);
        std::printf("[DTZ 2v2] %s OK (solve=%.2fs verify=%.2fs max_dtz=%d gt150=%lld)\n",
                    out_path.filename().string().c_str(), solve_s, ver_s, max_dtz, (long long)gt150);
        std::fflush(stdout);
    }

    void verify_dtz(const typename Base::Deps2v2& deps, int& max_dtz, int64_t& gt150) const {
        uint8_t mv[32];
        for (uint64_t i = 0; i < N4; ++i) {
            int8_t r = wdl[i];
            if (r == INVALID) continue;
            if (r == DRAW) {
                if (dtz[i] != -1) { std::fprintf(stderr, "2v2 DTZ DRAW != -1\n"); std::abort(); }
                continue;
            }
            if (dtz[i] > max_dtz) max_dtz = dtz[i];
            if (dtz[i] > 150) ++gt150;

            int wk, wa, bk, bb, turn;
            Base::decode(i, wk, wa, bk, bb, turn);
            int16_t min_w = 30000, max_l = -1;
            int total_deg = 0;

            auto consider = [&](bool zeroing, int8_t cr, int16_t cz) {
                ++total_deg;
                int16_t val = zeroing ? 1 : static_cast<int16_t>(cz + 1);
                if (r == WIN) {
                    if (cr == LOSS && val < min_w) min_w = val;
                } else {
                    if (cr != WIN) { std::fprintf(stderr, "2v2 DTZ LOSS child not WIN\n"); std::abort(); }
                    if (val > max_l) max_l = val;
                }
            };

            if (turn == WHITE) {
                bool wkp = Base::w_k_pow(wk, wa), wqp = Base::w_q_pow(wk, wa);
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, wa, bk, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nwk = mv[k];
                    if (!ROYAL_A && Base::white_in_check(nwk, wa, bk, bb)) continue;
                    uint64_t j = Base::encode(nwk, wa, bk, bb, BLACK);
                    consider(false, wdl[j], dtz[j]);
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, WHITE, wk, bb, wkp, wa, bk, land)) {
                    if (ROYAL_A || !K_ADJ[bk][land]) {
                        consider(true, Base::probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bk, WEAK).first, 0);
                    }
                }
                if constexpr (ROYAL_B) {
                    if (piece_capture_dest(PT_K, WHITE, wk, bk, wkp, wa, bb, land)) {
                        consider(true, Base::probe_canon_tb3(*deps.tb3_A, WHITE, land, wa, bb, WEAK).first, 0);
                    }
                }
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) {
                        return K_ADJ[bk][f1] || piece_attacks(PT_B, BLACK, bb, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(wa, WHITE, wk, bk, bb, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nwa = mv[k];
                        if (Base::white_in_check(wk, nwa, bk, bb)) continue;
                        uint64_t j = Base::encode(wk, nwa, bk, bb, BLACK);
                        consider(true, wdl[j], 0);
                        if (in_enemy_terr(nwa, WHITE)) {
                            if (on_rank9(nwa)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_canon_2v2(*deps.tb2_wprom[pt2], pt2, PT_B, wk, nwa, bk, bb, BLACK).first, 0);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_canon_2v2(*deps.tb2_wprom[pt2], pt2, PT_B, wk, nwa, bk, bb, BLACK).first, 0);
                            }
                        }
                    }
                    int px = wa % COLS, py = wa / COLS;
                    if (py < ROWS - 1) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py + 1) * COLS + nx;
                            if (csq == bb && !K_ADJ[bk][wk]) {
                                consider(true, Base::probe_canon_tb3(*deps.tb3_A, WHITE, wk, csq, bk, WEAK).first, 0);
                                if (in_enemy_terr(csq, WHITE)) {
                                    if (on_rank9(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_canon_tb3(*deps.tb3_prom[pt2], WHITE, wk, csq, bk, WEAK).first, 0);
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_canon_tb3(*deps.tb3_prom[pt2], WHITE, wk, csq, bk, WEAK).first, 0);
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, wa, wqp, wk, bk, bb, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nwa = mv[k];
                        if (!ROYAL_A && Base::white_in_check(wk, nwa, bk, bb)) continue;
                        uint64_t j = Base::encode(wk, nwa, bk, bb, BLACK);
                        consider(false, wdl[j], dtz[j]);
                    }
                    if (piece_capture_dest(PT_A, WHITE, wa, bb, wqp, wk, bk, land)) {
                        if (ROYAL_A || !K_ADJ[bk][wk]) {
                            consider(true, Base::probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bk, WEAK).first, 0);
                        }
                    }
                    if constexpr (ROYAL_B) {
                        if (piece_capture_dest(PT_A, WHITE, wa, bk, wqp, wk, bb, land)) {
                            consider(true, Base::probe_canon_tb3(*deps.tb3_A, WHITE, wk, land, bb, WEAK).first, 0);
                        }
                    }
                }
            } else {
                bool wkp = Base::w_k_pow(wk, wa), wqp = Base::w_q_pow(wk, wa);
                bool bkp = Base::b_k_pow(bk, bb), bqp = Base::b_q_pow(bk, bb);
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, bk, bkp, wk, wa, bb, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nbk = mv[k];
                    if (!ROYAL_B && Base::black_in_check(wk, wa, nbk, bb)) continue;
                    uint64_t j = Base::encode(wk, wa, nbk, bb, WHITE);
                    consider(false, wdl[j], dtz[j]);
                }
                uint8_t land = 0;
                if (piece_capture_dest(PT_K, BLACK, bk, wa, bkp, wk, bb, land)) {
                    if (ROYAL_B || !K_ADJ[wk][land]) {
                        consider(true, Base::probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wk, STRONG).first, 0);
                    }
                }
                if constexpr (ROYAL_A) {
                    if (piece_capture_dest(PT_K, BLACK, bk, wk, bkp, wa, bb, land)) {
                        if (ROYAL_B || !K_ADJ[wa][land]) {
                            consider(true, Base::probe_canon_tb3(*deps.tb3_B, BLACK, land, bb, wa, STRONG).first, 0);
                        }
                    }
                }
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) {
                        if constexpr (ROYAL_A) {
                            return piece_attacks(PT_K, WHITE, wk, f1, wkp, wa, bk) ||
                                   piece_attacks(PT_Q, WHITE, wa, f1, wqp, wk, bk);
                        }
                        return K_ADJ[wk][f1] || piece_attacks(PT_A, WHITE, wa, f1, false, wk, bk);
                    };
                    gen_pawn_pushes(bb, BLACK, wk, wa, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nbb = mv[k];
                        if (Base::black_in_check(wk, wa, bk, nbb)) continue;
                        uint64_t j = Base::encode(wk, wa, bk, nbb, WHITE);
                        consider(true, wdl[j], 0);
                        if (in_enemy_terr(nbb, BLACK)) {
                            if (on_rank0(nbb)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_canon_2v2(*deps.tb2_bprom[pt2], PT_A, pt2, wk, wa, bk, nbb, WHITE).first, 0);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_canon_2v2(*deps.tb2_bprom[pt2], PT_A, pt2, wk, wa, bk, nbb, WHITE).first, 0);
                            }
                        }
                    }
                    int px = bb % COLS, py = bb / COLS;
                    if (py > 0) {
                        for (int dx : {-1, 1}) {
                            int nx = px + dx;
                            if (nx < 0 || nx >= COLS) continue;
                            int csq = (py - 1) * COLS + nx;
                            if (csq == wa && !K_ADJ[wk][bk]) {
                                consider(true, Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wk, STRONG).first, 0);
                                if (in_enemy_terr(csq, BLACK)) {
                                    if (on_rank0(csq)) {
                                        for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wk, STRONG).first, 0);
                                    } else {
                                        for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wk, STRONG).first, 0);
                                    }
                                }
                            }
                            if constexpr (ROYAL_A) {
                                if (csq == wk && !K_ADJ[wa][bk]) {
                                    consider(true, Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, csq, wa, STRONG).first, 0);
                                    if (in_enemy_terr(csq, BLACK)) {
                                        if (on_rank0(csq)) {
                                            for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wa, STRONG).first, 0);
                                        } else {
                                            for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_canon_tb3(*deps.tb3_prom[pt2], BLACK, bk, csq, wa, STRONG).first, 0);
                                        }
                                    }
                                }
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, bb, bqp, wk, wa, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int nbb = mv[k];
                        if (!ROYAL_B && Base::black_in_check(wk, wa, bk, nbb)) continue;
                        uint64_t j = Base::encode(wk, wa, bk, nbb, WHITE);
                        consider(false, wdl[j], dtz[j]);
                    }
                    if (piece_capture_dest(PT_B, BLACK, bb, wa, bqp, wk, bk, land)) {
                        if (ROYAL_B || !K_ADJ[wk][bk]) {
                            consider(true, Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wk, STRONG).first, 0);
                        }
                    }
                    if constexpr (ROYAL_A) {
                        if (piece_capture_dest(PT_B, BLACK, bb, wk, bqp, wa, bk, land)) {
                            if (ROYAL_B || !K_ADJ[wa][bk]) {
                                consider(true, Base::probe_canon_tb3(*deps.tb3_B, BLACK, bk, land, wa, STRONG).first, 0);
                            }
                        }
                    }
                }
            }

            if constexpr (PT_A == PT_B) {
                uint64_t j = Base::encode(FLIP_Y[bk], FLIP_Y[bb], FLIP_Y[wk], FLIP_Y[wa], 1 - turn);
                if (dtz[j] != dtz[i]) {
                    std::fprintf(stderr, "2v2 DTZ EQUAL SYM MISMATCH (%d,%d,%d,%d,t=%d)\n", wk, wa, bk, bb, turn);
                    std::abort();
                }
            }

            int16_t exp_z = (r == WIN) ? min_w : (total_deg == 0 ? 0 : max_l);
            if (dtz[i] != exp_z || dtz[i] < (r == WIN ? 1 : 0) || dtz[i] > dtm[i]) {
                std::fprintf(stderr, "2v2 DTZ VERIFY FAIL A=%d B=%d (%d,%d,%d,%d,t=%d) wdl=%d dtm=%d dtz=%d exp=%d\n",
                             (int)PT_A, (int)PT_B, wk, wa, bk, bb, turn, r, dtm[i], dtz[i], exp_z);
                std::abort();
            }
        }
    }
};

template <PieceType PT_A, PieceType PT_B>
struct Solver3v1Dtz {
    using Base = Solver3v1<PT_A, PT_B>;
    static constexpr bool ROYAL_A = Base::ROYAL_A;
    static constexpr bool SAME_PAIR = Base::SAME_PAIR;
    static constexpr bool P1_IS_P = Base::P1_IS_P;
    static constexpr bool P2_IS_P = Base::P2_IS_P;
    static constexpr bool HAS_Y_SYM = Base::HAS_Y_SYM;
    static constexpr int WK_COUNT = Base::WK_COUNT;
    static constexpr int P1_SQ = Base::P1_SQ;
    static constexpr int P2_SQ = Base::P2_SQ;
    static constexpr uint64_t HALF_N4 = Base::HALF_N4;
    static constexpr uint64_t N4 = Base::N4;

    TBCache& cache;
    std::vector<int8_t> wdl;
    std::vector<int16_t> dtm;
    std::vector<int16_t> dtz;

    explicit Solver3v1Dtz(TBCache& c) : cache(c), wdl(N4, INVALID), dtm(N4, -1), dtz(N4, -1) {}

    void solve_and_save(const fs::path& dir, const fs::path& out_path) {
        auto t0 = std::chrono::steady_clock::now();
        {
            MmtbTable self_tb;
            self_tb.load_full(dir / tb_filename(false, true, PT_A, PT_B));
            for (uint64_t s_idx = 0; s_idx < HALF_N4; ++s_idx) {
                int wk, p1, p2, bk, dummy;
                Base::decode(s_idx, wk, p1, p2, bk, dummy);
                if (wk == p1 || wk == p2 || wk == bk || p1 == p2 || p1 == bk || p2 == bk) continue;
                if (!ROYAL_A && K_ADJ[wk][bk]) continue;

                uint64_t b_idx = s_idx + HALF_N4;
                auto pb = self_tb.lookup_3v1(wk, p1, p2, bk, BLACK);
                wdl[b_idx] = pb.first; dtm[b_idx] = pb.second;
                if (!Base::black_in_check(wk, p1, p2, bk)) {
                    auto ps = self_tb.lookup_3v1(wk, p1, p2, bk, WHITE);
                    wdl[s_idx] = ps.first; dtm[s_idx] = ps.second;
                }
            }
        }

        typename Base::Deps3v1 deps = Base(cache).load_deps();
        std::vector<uint8_t> deg(N4, 0);
        std::vector<std::vector<uint64_t>> win_b(256), loss_b(256);
        uint8_t mv[32];

        for (uint64_t s_idx = 0; s_idx < HALF_N4; ++s_idx) {
            int wk, p1, p2, bk, dummy;
            Base::decode(s_idx, wk, p1, p2, bk, dummy);
            if (wk == p1 || wk == p2 || wk == bk || p1 == p2 || p1 == bk || p2 == bk) continue;
            if (!ROYAL_A && K_ADJ[wk][bk]) continue;

            // --- Init BLACK (turn = 1) ---
            uint64_t b_idx = s_idx + HALF_N4;
            if (wdl[b_idx] == WIN || wdl[b_idx] == LOSS) {
                uint8_t nc_deg = 0;
                bool zeroing_win = false, has_zeroing = false;
                auto z_out = [&](std::pair<int8_t, int16_t> pr) {
                    has_zeroing = true;
                    if (pr.first == LOSS) zeroing_win = true;
                };

                for (int k = 0; k < K_NEI[bk].n; ++k) {
                    int nbk = K_NEI[bk].sq[k];
                    if (!ROYAL_A && K_ADJ[wk][nbk]) continue;
                    if constexpr (ROYAL_A) {
                        if (nbk == wk) {
                            if (!K_ADJ[p1][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, p1)) {
                                z_out(deps.tb3_cap1->lookup_tb3(p1, p2, nbk, STRONG));
                            }
                            continue;
                        }
                        if (nbk == p1) {
                            if (!K_ADJ[wk][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                z_out(deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG));
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_K, WHITE, wk, nbk, Base::w_k_pow(wk, p1), p1) &&
                                !piece_attacks(PT_Q, WHITE, p1, nbk, Base::w_q_pow(wk, p1), wk)) {
                                z_out(deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG));
                            }
                            continue;
                        }
                    } else {
                        if (nbk == p1) {
                            if (!piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                z_out(deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG));
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_A, WHITE, p1, nbk, false, wk)) {
                                z_out(deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG));
                            }
                            continue;
                        }
                    }
                    if (!Base::black_in_check(wk, p1, p2, nbk)) ++nc_deg;
                }

                if (wdl[b_idx] == WIN) {
                    if (zeroing_win) {
                        dtz[b_idx] = 1;
                        win_b[1].push_back(b_idx);
                    }
                } else {
                    if (nc_deg == 0) {
                        int16_t fd = has_zeroing ? 1 : 0;
                        dtz[b_idx] = fd;
                        loss_b[fd].push_back(b_idx);
                    } else {
                        deg[b_idx] = nc_deg;
                    }
                }
            }

            // --- Init WHITE (turn = 0) ---
            if (wdl[s_idx] == WIN || wdl[s_idx] == LOSS) {
                uint8_t nc_deg = 0;
                bool zeroing_win = false, has_zeroing = false;
                bool wkp = Base::w_k_pow(wk, p1), wqp = Base::w_q_pow(wk, p1);
                auto z_out = [&](std::pair<int8_t, int16_t> pr) {
                    has_zeroing = true;
                    if (pr.first == LOSS) zeroing_win = true;
                };

                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, bk, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    if (ROYAL_A || !K_ADJ[mv[k]][bk]) ++nc_deg;
                }
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p1, WHITE, wk, p2, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np1 = mv[k];
                        has_zeroing = true;
                        if (wdl[Base::encode(wk, np1, p2, bk, BLACK)] == LOSS) zeroing_win = true;
                        if (in_enemy_terr(np1, WHITE)) {
                            if (on_rank9(np1)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) z_out(Base::probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK));
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) z_out(Base::probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK));
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, p1, wqp, wk, p2, bk, mv, cnt);
                    nc_deg = static_cast<uint8_t>(nc_deg + cnt);
                }
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p2, WHITE, wk, p1, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np2 = mv[k];
                        has_zeroing = true;
                        if (wdl[Base::encode(wk, p1, np2, bk, BLACK)] == LOSS) zeroing_win = true;
                        if (in_enemy_terr(np2, WHITE)) {
                            if (on_rank9(np2)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) z_out(Base::probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK));
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) z_out(Base::probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK));
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, p2, false, wk, p1, bk, mv, cnt);
                    nc_deg = static_cast<uint8_t>(nc_deg + cnt);
                }

                if (wdl[s_idx] == WIN) {
                    if (zeroing_win) {
                        dtz[s_idx] = 1;
                        win_b[1].push_back(s_idx);
                    }
                } else {
                    if (nc_deg == 0) {
                        int16_t fd = has_zeroing ? 1 : 0;
                        dtz[s_idx] = fd;
                        loss_b[fd].push_back(s_idx);
                    } else {
                        deg[s_idx] = nc_deg;
                    }
                }
            }
        }

        auto emit_white_nq_preds = [&](int wk, int p1, int p2, int bk, auto&& fn) {
            uint8_t mv2[32];
            int cnt = 0;
            bool wkp = Base::w_k_pow(wk, p1), wqp = Base::w_q_pow(wk, p1);

            if constexpr (ROYAL_A) {
                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (wkp && on_rank0(old_wk) && !K_ADJ[wk][old_wk]) continue;
                    fn(Base::encode(old_wk, p1, p2, bk, WHITE));
                }
                if (on_rank0(wk) && on_rank0(p1)) {
                    gen_quiet_nonpawn(PT_K, wk, true, p1, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (!on_rank0(old_wk) && !K_ADJ[wk][old_wk]) fn(Base::encode(old_wk, p1, p2, bk, WHITE));
                    }
                }
                if ((wk % COLS) <= 3) {
                    int uf_wk = FLIP_X[wk], uf_p1 = FLIP_X[p1], uf_p2 = FLIP_X[p2], uf_bk = FLIP_X[bk];
                    bool uf_kp = Base::w_k_pow(uf_wk, uf_p1);
                    gen_quiet_nonpawn(PT_K, uf_wk, uf_kp, uf_p1, uf_p2, uf_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) >= HALF_COLS) continue;
                        if (uf_kp && on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) continue;
                        fn(Base::encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                    }
                    if (on_rank0(uf_wk) && on_rank0(uf_p1)) {
                        gen_quiet_nonpawn(PT_K, uf_wk, true, uf_p1, uf_p2, uf_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) >= HALF_COLS) continue;
                            if (!on_rank0(old_wk) && !K_ADJ[uf_wk][old_wk]) fn(Base::encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                        }
                    }
                }
                gen_quiet_nonpawn(PT_Q, p1, wqp, wk, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_p1 = mv2[k];
                    if (wqp && on_rank0(old_p1) && !K_ADJ[p1][old_p1]) continue;
                    fn(Base::encode(wk, old_p1, p2, bk, WHITE));
                }
                if (on_rank0(p1) && on_rank0(wk)) {
                    gen_quiet_nonpawn(PT_Q, p1, true, wk, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_p1 = mv2[k];
                        if (!on_rank0(old_p1) && !K_ADJ[p1][old_p1]) fn(Base::encode(wk, old_p1, p2, bk, WHITE));
                    }
                }
            } else {
                gen_quiet_nonpawn(PT_K, wk, false, p1, p2, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int old_wk = mv2[k];
                    if ((old_wk % COLS) >= HALF_COLS) continue;
                    if (HAS_Y_SYM && (old_wk / COLS) >= HALF_ROWS) continue;
                    fn(Base::encode(old_wk, p1, p2, bk, WHITE));
                }
                if ((wk % COLS) == 3) {
                    int uf_wk = FLIP_X[wk], uf_p1 = FLIP_X[p1], uf_p2 = FLIP_X[p2], uf_bk = FLIP_X[bk];
                    gen_quiet_nonpawn(PT_K, uf_wk, false, uf_p1, uf_p2, uf_bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int old_wk = mv2[k];
                        if ((old_wk % COLS) == 4 && (!HAS_Y_SYM || (old_wk / COLS) < HALF_ROWS)) {
                            fn(Base::encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                        }
                    }
                }
                if constexpr (HAS_Y_SYM) {
                    if ((wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[wk], uf_p1 = FLIP_Y[p1], uf_p2 = FLIP_Y[p2], uf_bk = FLIP_Y[bk];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_p1, uf_p2, uf_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk / COLS) == 4 && (old_wk % COLS) < HALF_COLS) {
                                fn(Base::encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                            }
                        }
                    }
                    if ((wk % COLS) == 3 && (wk / COLS) == 4) {
                        int uf_wk = FLIP_Y[FLIP_X[wk]], uf_p1 = FLIP_Y[FLIP_X[p1]];
                        int uf_p2 = FLIP_Y[FLIP_X[p2]], uf_bk = FLIP_Y[FLIP_X[bk]];
                        gen_quiet_nonpawn(PT_K, uf_wk, false, uf_p1, uf_p2, uf_bk, mv2, cnt);
                        for (int k = 0; k < cnt; ++k) {
                            int old_wk = mv2[k];
                            if ((old_wk % COLS) == 4 && (old_wk / COLS) == 4) {
                                fn(Base::encode(old_wk, uf_p1, uf_p2, uf_bk, WHITE));
                            }
                        }
                    }
                }
                if constexpr (!P1_IS_P) {
                    gen_quiet_nonpawn(PT_A, p1, false, wk, p2, bk, mv2, cnt);
                    for (int k = 0; k < cnt; ++k) fn(Base::encode(wk, mv2[k], p2, bk, WHITE));
                }
            }
            if constexpr (!P2_IS_P) {
                gen_quiet_nonpawn(PT_B, p2, false, wk, p1, bk, mv2, cnt);
                for (int k = 0; k < cnt; ++k) fn(Base::encode(wk, p1, mv2[k], bk, WHITE));
            }
        };

        for (size_t d = 0; d < loss_b.size() || d < win_b.size(); ++d) {
            if (d < loss_b.size() && !loss_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= win_b.size()) win_b.resize(nd + 64);
                for (uint64_t child : loss_b[d]) {
                    int wk, p1, p2, bk, turn;
                    Base::decode(child, wk, p1, p2, bk, turn);
                    auto mark_win = [&](uint64_t pre) {
                        if (wdl[pre] == WIN && dtz[pre] == -1) {
                            dtz[pre] = nd;
                            win_b[nd].push_back(pre);
                        }
                    };
                    if (turn == BLACK) emit_white_nq_preds(wk, p1, p2, bk, mark_win);
                    else {
                        for (int k = 0; k < K_NEI[bk].n; ++k) {
                            int old_bk = K_NEI[bk].sq[k];
                            if (old_bk == wk || old_bk == p1 || old_bk == p2) continue;
                            mark_win(Base::encode(wk, p1, p2, old_bk, BLACK));
                        }
                    }
                }
                std::vector<uint64_t>().swap(loss_b[d]);
            }
            if (d < win_b.size() && !win_b[d].empty()) {
                int16_t nd = static_cast<int16_t>(d + 1);
                if (size_t(nd + 2) >= loss_b.size()) loss_b.resize(nd + 64);
                for (uint64_t child : win_b[d]) {
                    int wk, p1, p2, bk, turn;
                    Base::decode(child, wk, p1, p2, bk, turn);
                    auto dec_pre = [&](uint64_t pre) {
                        if (wdl[pre] == LOSS && dtz[pre] == -1 && --deg[pre] == 0) {
                            dtz[pre] = nd;
                            loss_b[nd].push_back(pre);
                        }
                    };
                    if (turn == BLACK) emit_white_nq_preds(wk, p1, p2, bk, dec_pre);
                    else {
                        for (int k = 0; k < K_NEI[bk].n; ++k) {
                            int old_bk = K_NEI[bk].sq[k];
                            if (old_bk == wk || old_bk == p1 || old_bk == p2) continue;
                            dec_pre(Base::encode(wk, p1, p2, old_bk, BLACK));
                        }
                    }
                }
                std::vector<uint64_t>().swap(win_b[d]);
            }
        }

        double solve_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        auto tv = std::chrono::steady_clock::now();
        int max_dtz = 0;
        int64_t gt150 = 0;
        verify_dtz(deps, max_dtz, gt150);
        double ver_s = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv).count();

        uint32_t flags = FLAG_IS_3V1;
        if constexpr (HAS_Y_SYM) flags |= FLAG_HAS_Y_SYM;
        if constexpr (SAME_PAIR) flags |= FLAG_SAME_PAIR;
        MmtbTable::save_dtz(out_path, flags, PT_A, PT_B, WK_COUNT, P1_SQ, P2_SQ, N4, wdl, dtz);
        std::printf("[DTZ 3v1] %s OK (solve=%.2fs verify=%.2fs max_dtz=%d gt150=%lld)\n",
                    out_path.filename().string().c_str(), solve_s, ver_s, max_dtz, (long long)gt150);
        std::fflush(stdout);
    }

    void verify_dtz(const typename Base::Deps3v1& deps, int& max_dtz, int64_t& gt150) const {
        uint8_t mv[32];
        for (uint64_t i = 0; i < N4; ++i) {
            int8_t r = wdl[i];
            if (r == INVALID) continue;
            if (r == DRAW) {
                if (dtz[i] != -1) { std::fprintf(stderr, "3v1 DTZ DRAW != -1\n"); std::abort(); }
                continue;
            }
            if (dtz[i] > max_dtz) max_dtz = dtz[i];
            if (dtz[i] > 150) ++gt150;

            int wk, p1, p2, bk, turn;
            Base::decode(i, wk, p1, p2, bk, turn);
            int16_t min_w = 30000, max_l = -1;
            int total_deg = 0;
            auto consider = [&](bool zeroing, int8_t cr, int16_t cz) {
                ++total_deg;
                int16_t val = zeroing ? 1 : static_cast<int16_t>(cz + 1);
                if (r == WIN) {
                    if (cr == LOSS && val < min_w) min_w = val;
                } else {
                    if (cr != WIN) { std::fprintf(stderr, "3v1 DTZ LOSS child not WIN\n"); std::abort(); }
                    if (val > max_l) max_l = val;
                }
            };

            if (turn == WHITE) {
                bool wkp = Base::w_k_pow(wk, p1), wqp = Base::w_q_pow(wk, p1);
                int cnt = 0;
                gen_quiet_nonpawn(PT_K, wk, wkp, p1, p2, bk, mv, cnt);
                for (int k = 0; k < cnt; ++k) {
                    int nwk = mv[k];
                    if (!ROYAL_A && K_ADJ[nwk][bk]) continue;
                    uint64_t j = Base::encode(nwk, p1, p2, bk, BLACK);
                    consider(false, wdl[j], dtz[j]);
                }
                if constexpr (P1_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p1, WHITE, wk, p2, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np1 = mv[k];
                        uint64_t j = Base::encode(wk, np1, p2, bk, BLACK);
                        consider(true, wdl[j], 0);
                        if (in_enemy_terr(np1, WHITE)) {
                            if (on_rank9(np1)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK).first, 0);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_prom3v1(*deps.tb3v1_prom1[pt2], pt2, PT_B, wk, np1, p2, bk, WEAK).first, 0);
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_A, p1, wqp, wk, p2, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        uint64_t j = Base::encode(wk, mv[k], p2, bk, BLACK);
                        consider(false, wdl[j], dtz[j]);
                    }
                }
                if constexpr (P2_IS_P) {
                    auto mid_atk = [&](int f1) { return K_ADJ[bk][f1]; };
                    gen_pawn_pushes(p2, WHITE, wk, p1, bk, mid_atk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        int np2 = mv[k];
                        uint64_t j = Base::encode(wk, p1, np2, bk, BLACK);
                        consider(true, wdl[j], 0);
                        if (in_enemy_terr(np2, WHITE)) {
                            if (on_rank9(np2)) {
                                for (PieceType pt2 : FINAL_PROM_TYPES) consider(true, Base::probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK).first, 0);
                            } else {
                                for (PieceType pt2 : TERR_PROM_TYPES) consider(true, Base::probe_prom3v1(*deps.tb3v1_prom2[pt2], PT_A, pt2, wk, p1, np2, bk, WEAK).first, 0);
                            }
                        }
                    }
                } else {
                    gen_quiet_nonpawn(PT_B, p2, false, wk, p1, bk, mv, cnt);
                    for (int k = 0; k < cnt; ++k) {
                        uint64_t j = Base::encode(wk, p1, mv[k], bk, BLACK);
                        consider(false, wdl[j], dtz[j]);
                    }
                }
            } else {
                for (int k = 0; k < K_NEI[bk].n; ++k) {
                    int nbk = K_NEI[bk].sq[k];
                    if (!ROYAL_A && K_ADJ[wk][nbk]) continue;
                    if constexpr (ROYAL_A) {
                        if (nbk == wk) {
                            if (!K_ADJ[p1][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, p1)) {
                                consider(true, deps.tb3_cap1->lookup_tb3(p1, p2, nbk, STRONG).first, 0);
                            }
                            continue;
                        }
                        if (nbk == p1) {
                            if (!K_ADJ[wk][nbk] && !piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                consider(true, deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG).first, 0);
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_K, WHITE, wk, nbk, Base::w_k_pow(wk, p1), p1) &&
                                !piece_attacks(PT_Q, WHITE, p1, nbk, Base::w_q_pow(wk, p1), wk)) {
                                consider(true, deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG).first, 0);
                            }
                            continue;
                        }
                    } else {
                        if (nbk == p1) {
                            if (!piece_attacks(PT_B, WHITE, p2, nbk, false, wk)) {
                                consider(true, deps.tb3_cap1->lookup_tb3(wk, p2, nbk, STRONG).first, 0);
                            }
                            continue;
                        }
                        if (nbk == p2) {
                            if (!piece_attacks(PT_A, WHITE, p1, nbk, false, wk)) {
                                consider(true, deps.tb3_cap2->lookup_tb3(wk, p1, nbk, STRONG).first, 0);
                            }
                            continue;
                        }
                    }
                    if (Base::black_in_check(wk, p1, p2, nbk)) continue;
                    uint64_t j = Base::encode(wk, p1, p2, nbk, WHITE);
                    consider(false, wdl[j], dtz[j]);
                }
            }

            int16_t exp_z = (r == WIN) ? min_w : (total_deg == 0 ? 0 : max_l);
            if (dtz[i] != exp_z || dtz[i] < (r == WIN ? 1 : 0) || dtz[i] > dtm[i]) {
                std::fprintf(stderr, "3v1 DTZ VERIFY FAIL A=%d B=%d (%d,%d,%d,%d,t=%d) wdl=%d dtm=%d dtz=%d exp=%d\n",
                             (int)PT_A, (int)PT_B, wk, p1, p2, bk, turn, r, dtm[i], dtz[i], exp_z);
                std::abort();
            }
        }
    }
};

// =========================================================================
// Task dispatchers for all 79 endgames (Stages 0..6)
// =========================================================================
struct Job {
    std::string filename;
    std::function<void(const fs::path&, TBCache&)> run;
};

void exec_jobs(std::vector<Job>& jobs, int jobs_n, const fs::path& dir, TBCache& cache, bool force) {
    std::vector<Job> todo;
    for (auto& j : jobs) {
        fs::path p = dir / j.filename;
        if (!force && MmtbTable::verify_header_quick(p)) {
            std::printf("[SKIP] %s already exists\n", j.filename.c_str());
        } else {
            todo.push_back(std::move(j));
        }
    }
    if (todo.empty()) return;
    int nt = std::max(1, std::min(jobs_n, (int)todo.size()));
    std::atomic<size_t> next_idx{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < nt; ++t) {
        threads.emplace_back([&]() {
            while (true) {
                size_t k = next_idx.fetch_add(1);
                if (k >= todo.size()) break;
                todo[k].run(dir / todo[k].filename, cache);
            }
        });
    }
    for (auto& th : threads) th.join();
}

template <PieceType PT_A, PieceType PT_B>
Job make_2v2_job() {
    return Job{tb_filename(false, false, PT_A, PT_B),
               [](const fs::path& p, TBCache& c) { Solver2v2<PT_A, PT_B>(c).solve_and_save(p); }};
}

template <PieceType PT_A, PieceType PT_B>
Job make_3v1_job() {
    return Job{tb_filename(false, true, PT_A, PT_B),
               [](const fs::path& p, TBCache& c) { Solver3v1<PT_A, PT_B>(c).solve_and_save(p); }};
}

void build_stage(int stage, int jobs_n, const fs::path& dir, bool force) {
    TBCache cache{dir};
    if (stage == 0) {
        // 7 non-P TB3 first, then KP_K
        std::vector<Job> j0;
        for (PieceType pt : {PT_Q, PT_S, PT_R, PT_M, PT_B, PT_N, PT_C}) {
            j0.push_back(Job{tb_filename(true, false, pt, PT_NONE),
                             [pt](const fs::path& p, TBCache& c) { TB3Solver(pt, c).solve_and_save(p); }});
        }
        exec_jobs(j0, jobs_n, dir, cache, force);
        std::vector<Job> jp;
        jp.push_back(Job{tb_filename(true, false, PT_P, PT_NONE),
                         [](const fs::path& p, TBCache& c) { TB3Solver(PT_P, c).solve_and_save(p); }});
        exec_jobs(jp, 1, dir, cache, force);
    } else if (stage == 1) {
        // 28 pawnless 2-vs-2
        std::vector<Job> j = {
            make_2v2_job<PT_Q, PT_Q>(), make_2v2_job<PT_Q, PT_S>(), make_2v2_job<PT_Q, PT_R>(), make_2v2_job<PT_Q, PT_M>(),
            make_2v2_job<PT_Q, PT_B>(), make_2v2_job<PT_Q, PT_N>(), make_2v2_job<PT_Q, PT_C>(),
            make_2v2_job<PT_S, PT_S>(), make_2v2_job<PT_S, PT_R>(), make_2v2_job<PT_S, PT_M>(),
            make_2v2_job<PT_S, PT_B>(), make_2v2_job<PT_S, PT_N>(), make_2v2_job<PT_S, PT_C>(),
            make_2v2_job<PT_R, PT_R>(), make_2v2_job<PT_R, PT_M>(), make_2v2_job<PT_R, PT_B>(), make_2v2_job<PT_R, PT_N>(), make_2v2_job<PT_R, PT_C>(),
            make_2v2_job<PT_M, PT_M>(), make_2v2_job<PT_M, PT_B>(), make_2v2_job<PT_M, PT_N>(), make_2v2_job<PT_M, PT_C>(),
            make_2v2_job<PT_B, PT_B>(), make_2v2_job<PT_B, PT_N>(), make_2v2_job<PT_B, PT_C>(),
            make_2v2_job<PT_N, PT_N>(), make_2v2_job<PT_N, PT_C>(),
            make_2v2_job<PT_C, PT_C>()
        };
        exec_jobs(j, jobs_n, dir, cache, force);
    } else if (stage == 2) {
        std::vector<Job> j = {
            make_2v2_job<PT_Q, PT_P>(), make_2v2_job<PT_S, PT_P>(), make_2v2_job<PT_R, PT_P>(), make_2v2_job<PT_M, PT_P>(),
            make_2v2_job<PT_B, PT_P>(), make_2v2_job<PT_N, PT_P>(), make_2v2_job<PT_C, PT_P>()
        };
        exec_jobs(j, jobs_n, dir, cache, force);
    } else if (stage == 3) {
        std::vector<Job> j = { make_2v2_job<PT_P, PT_P>() };
        exec_jobs(j, 1, dir, cache, force);
    } else if (stage == 4) {
        // 27 pawnless 3-vs-1 (Q+Q excluded)
        std::vector<Job> j = {
            make_3v1_job<PT_Q, PT_S>(), make_3v1_job<PT_Q, PT_R>(), make_3v1_job<PT_Q, PT_M>(),
            make_3v1_job<PT_Q, PT_B>(), make_3v1_job<PT_Q, PT_N>(), make_3v1_job<PT_Q, PT_C>(),
            make_3v1_job<PT_S, PT_S>(), make_3v1_job<PT_S, PT_R>(), make_3v1_job<PT_S, PT_M>(),
            make_3v1_job<PT_S, PT_B>(), make_3v1_job<PT_S, PT_N>(), make_3v1_job<PT_S, PT_C>(),
            make_3v1_job<PT_R, PT_R>(), make_3v1_job<PT_R, PT_M>(), make_3v1_job<PT_R, PT_B>(), make_3v1_job<PT_R, PT_N>(), make_3v1_job<PT_R, PT_C>(),
            make_3v1_job<PT_M, PT_M>(), make_3v1_job<PT_M, PT_B>(), make_3v1_job<PT_M, PT_N>(), make_3v1_job<PT_M, PT_C>(),
            make_3v1_job<PT_B, PT_B>(), make_3v1_job<PT_B, PT_N>(), make_3v1_job<PT_B, PT_C>(),
            make_3v1_job<PT_N, PT_N>(), make_3v1_job<PT_N, PT_C>(),
            make_3v1_job<PT_C, PT_C>()
        };
        exec_jobs(j, jobs_n, dir, cache, force);
    } else if (stage == 5) {
        std::vector<Job> j = {
            make_3v1_job<PT_Q, PT_P>(), make_3v1_job<PT_S, PT_P>(), make_3v1_job<PT_R, PT_P>(), make_3v1_job<PT_M, PT_P>(),
            make_3v1_job<PT_B, PT_P>(), make_3v1_job<PT_N, PT_P>(), make_3v1_job<PT_C, PT_P>()
        };
        exec_jobs(j, jobs_n, dir, cache, force);
    } else if (stage == 6) {
        std::vector<Job> j = { make_3v1_job<PT_P, PT_P>() };
        exec_jobs(j, 1, dir, cache, force);
    }
}

void exec_dtz_jobs(std::vector<Job>& jobs, int jobs_n, const fs::path& dir, TBCache& cache, bool force) {
    std::vector<Job> todo;
    for (auto& j : jobs) {
        fs::path p = dir / j.filename;
        if (!force && MmtbTable::verify_dtz_header_quick(p)) {
            std::printf("[SKIP] %s already exists\n", j.filename.c_str());
        } else {
            todo.push_back(std::move(j));
        }
    }
    if (todo.empty()) return;
    int nt = std::max(1, std::min(jobs_n, (int)todo.size()));
    std::atomic<size_t> next_idx{0};
    std::vector<std::thread> threads;
    for (int t = 0; t < nt; ++t) {
        threads.emplace_back([&]() {
            while (true) {
                size_t k = next_idx.fetch_add(1);
                if (k >= todo.size()) break;
                todo[k].run(dir / todo[k].filename, cache);
            }
        });
    }
    for (auto& th : threads) th.join();
}

template <PieceType PT_A, PieceType PT_B>
Job make_2v2_dtz_job(const fs::path& dir) {
    return Job{dtz_filename(false, false, PT_A, PT_B),
               [dir](const fs::path& p, TBCache& c) { Solver2v2Dtz<PT_A, PT_B>(c).solve_and_save(dir, p); }};
}

template <PieceType PT_A, PieceType PT_B>
Job make_3v1_dtz_job(const fs::path& dir) {
    return Job{dtz_filename(false, true, PT_A, PT_B),
               [dir](const fs::path& p, TBCache& c) { Solver3v1Dtz<PT_A, PT_B>(c).solve_and_save(dir, p); }};
}

void build_dtz_all(int jobs_n, const fs::path& dir, bool force) {
    TBCache cache{dir};
    // KP_K.mmdtz
    {
        std::vector<Job> j = {
            Job{dtz_filename(true, false, PT_P, PT_NONE),
                [dir](const fs::path& p, TBCache& c) { TB3P_DtzSolver(c).solve_and_save(dir, p); }}
        };
        exec_dtz_jobs(j, 1, dir, cache, force);
    }
    // 28 pawnless 2v2
    {
        std::vector<Job> j = {
            make_2v2_dtz_job<PT_Q, PT_Q>(dir), make_2v2_dtz_job<PT_Q, PT_S>(dir), make_2v2_dtz_job<PT_Q, PT_R>(dir), make_2v2_dtz_job<PT_Q, PT_M>(dir),
            make_2v2_dtz_job<PT_Q, PT_B>(dir), make_2v2_dtz_job<PT_Q, PT_N>(dir), make_2v2_dtz_job<PT_Q, PT_C>(dir),
            make_2v2_dtz_job<PT_S, PT_S>(dir), make_2v2_dtz_job<PT_S, PT_R>(dir), make_2v2_dtz_job<PT_S, PT_M>(dir),
            make_2v2_dtz_job<PT_S, PT_B>(dir), make_2v2_dtz_job<PT_S, PT_N>(dir), make_2v2_dtz_job<PT_S, PT_C>(dir),
            make_2v2_dtz_job<PT_R, PT_R>(dir), make_2v2_dtz_job<PT_R, PT_M>(dir), make_2v2_dtz_job<PT_R, PT_B>(dir), make_2v2_dtz_job<PT_R, PT_N>(dir), make_2v2_dtz_job<PT_R, PT_C>(dir),
            make_2v2_dtz_job<PT_M, PT_M>(dir), make_2v2_dtz_job<PT_M, PT_B>(dir), make_2v2_dtz_job<PT_M, PT_N>(dir), make_2v2_dtz_job<PT_M, PT_C>(dir),
            make_2v2_dtz_job<PT_B, PT_B>(dir), make_2v2_dtz_job<PT_B, PT_N>(dir), make_2v2_dtz_job<PT_B, PT_C>(dir),
            make_2v2_dtz_job<PT_N, PT_N>(dir), make_2v2_dtz_job<PT_N, PT_C>(dir),
            make_2v2_dtz_job<PT_C, PT_C>(dir)
        };
        exec_dtz_jobs(j, jobs_n, dir, cache, force);
        cache.clear_non_3pc();
    }
    // 7 * vs P 2v2
    {
        std::vector<Job> j = {
            make_2v2_dtz_job<PT_Q, PT_P>(dir), make_2v2_dtz_job<PT_S, PT_P>(dir), make_2v2_dtz_job<PT_R, PT_P>(dir), make_2v2_dtz_job<PT_M, PT_P>(dir),
            make_2v2_dtz_job<PT_B, PT_P>(dir), make_2v2_dtz_job<PT_N, PT_P>(dir), make_2v2_dtz_job<PT_C, PT_P>(dir)
        };
        exec_dtz_jobs(j, std::min(jobs_n, 2), dir, cache, force);
        cache.clear_non_3pc();
    }
    // KP vs KP
    {
        std::vector<Job> j = { make_2v2_dtz_job<PT_P, PT_P>(dir) };
        exec_dtz_jobs(j, 1, dir, cache, force);
        cache.clear_non_3pc();
    }
    // 27 pawnless 3v1
    {
        std::vector<Job> j = {
            make_3v1_dtz_job<PT_Q, PT_S>(dir), make_3v1_dtz_job<PT_Q, PT_R>(dir), make_3v1_dtz_job<PT_Q, PT_M>(dir),
            make_3v1_dtz_job<PT_Q, PT_B>(dir), make_3v1_dtz_job<PT_Q, PT_N>(dir), make_3v1_dtz_job<PT_Q, PT_C>(dir),
            make_3v1_dtz_job<PT_S, PT_S>(dir), make_3v1_dtz_job<PT_S, PT_R>(dir), make_3v1_dtz_job<PT_S, PT_M>(dir),
            make_3v1_dtz_job<PT_S, PT_B>(dir), make_3v1_dtz_job<PT_S, PT_N>(dir), make_3v1_dtz_job<PT_S, PT_C>(dir),
            make_3v1_dtz_job<PT_R, PT_R>(dir), make_3v1_dtz_job<PT_R, PT_M>(dir), make_3v1_dtz_job<PT_R, PT_B>(dir), make_3v1_dtz_job<PT_R, PT_N>(dir), make_3v1_dtz_job<PT_R, PT_C>(dir),
            make_3v1_dtz_job<PT_M, PT_M>(dir), make_3v1_dtz_job<PT_M, PT_B>(dir), make_3v1_dtz_job<PT_M, PT_N>(dir), make_3v1_dtz_job<PT_M, PT_C>(dir),
            make_3v1_dtz_job<PT_B, PT_B>(dir), make_3v1_dtz_job<PT_B, PT_N>(dir), make_3v1_dtz_job<PT_B, PT_C>(dir),
            make_3v1_dtz_job<PT_N, PT_N>(dir), make_3v1_dtz_job<PT_N, PT_C>(dir),
            make_3v1_dtz_job<PT_C, PT_C>(dir)
        };
        exec_dtz_jobs(j, jobs_n, dir, cache, force);
        cache.clear_non_3pc();
    }
    // 7 *+P vs K 3v1
    {
        std::vector<Job> j = {
            make_3v1_dtz_job<PT_Q, PT_P>(dir), make_3v1_dtz_job<PT_S, PT_P>(dir), make_3v1_dtz_job<PT_R, PT_P>(dir), make_3v1_dtz_job<PT_M, PT_P>(dir),
            make_3v1_dtz_job<PT_B, PT_P>(dir), make_3v1_dtz_job<PT_N, PT_P>(dir), make_3v1_dtz_job<PT_C, PT_P>(dir)
        };
        exec_dtz_jobs(j, std::min(jobs_n, 2), dir, cache, force);
        cache.clear_non_3pc();
    }
    // KPP vs K
    {
        std::vector<Job> j = { make_3v1_dtz_job<PT_P, PT_P>(dir) };
        exec_dtz_jobs(j, 1, dir, cache, force);
        cache.clear_non_3pc();
    }
}

// =========================================================================
// Histogram & CSV Exporter
// =========================================================================
struct DistHist {
    std::vector<int64_t> counts;
    int64_t total = 0;
    int64_t leq_150 = 0;
    int max_ply = -1;

    void add(int d, int64_t mult) {
        if (d < 0) return;
        if (size_t(d) >= counts.size()) counts.resize(d + 64, 0);
        counts[d] += mult;
        total += mult;
        if (d <= 150) leq_150 += mult;
        if (d > max_ply) max_ply = d;
    }
    int percentile(int num, int den) const {
        if (total == 0) return -1;
        int64_t target = (total * num) / den;
        int64_t cum = 0;
        for (size_t d = 0; d < counts.size(); ++d) {
            cum += counts[d];
            if (cum > target) return static_cast<int>(d);
        }
        return max_ply;
    }
    int median() const { return percentile(1, 2); }
    int p95() const { return percentile(95, 100); }
    double pct_150() const { return total ? (100.0 * leq_150 / total) : 100.0; }
};

struct StatBundle {
    std::string category;
    std::string name;
    int64_t tot[2]{}, w_cnt[2]{}, d_cnt[2]{}, l_cnt[2]{};
    DistHist force_h[2], wwin_h[2], wlos_h[2];

    void record(int t, int8_t r, int16_t d, int mult) {
        tot[t] += mult;
        int8_t w_out = (t == WHITE) ? r : static_cast<int8_t>(-r);
        if (w_out == WIN) {
            w_cnt[t] += mult;
            force_h[t].add(d, mult);
            wwin_h[t].add(d, mult);
        } else if (w_out == DRAW) {
            d_cnt[t] += mult;
        } else {
            l_cnt[t] += mult;
            force_h[t].add(d, mult);
            wlos_h[t].add(d, mult);
        }
    }

    void write_csv(std::FILE* fs, std::FILE* fh) const {
        for (int t = 0; t < 2; ++t) {
            const char* side = (t == WHITE) ? "White" : "Black";
            double wp = 100.0 * w_cnt[t] / std::max<int64_t>(1, tot[t]);
            double dp = 100.0 * d_cnt[t] / std::max<int64_t>(1, tot[t]);
            double lp = 100.0 * l_cnt[t] / std::max<int64_t>(1, tot[t]);
            std::fprintf(fs, "%s,%s,%s,%lld,%lld,%lld,%lld,%.6f,%.6f,%.6f,%lld,%d,%d,%d,%.6f,%d,%d,%d,%d\n",
                         category.c_str(), name.c_str(), side,
                         (long long)tot[t], (long long)w_cnt[t], (long long)d_cnt[t], (long long)l_cnt[t],
                         wp, dp, lp,
                         (long long)force_h[t].total,
                         force_h[t].median(), force_h[t].p95(), force_h[t].max_ply, force_h[t].pct_150(),
                         wwin_h[t].median(), wwin_h[t].max_ply,
                         wlos_h[t].median(), wlos_h[t].max_ply);
            for (size_t d = 0; d < wwin_h[t].counts.size(); ++d) {
                if (wwin_h[t].counts[d] > 0) {
                    std::fprintf(fh, "%s,%s,%s,W-Win,%zu,%lld\n", category.c_str(), name.c_str(), side, d, (long long)wwin_h[t].counts[d]);
                }
            }
            for (size_t d = 0; d < wlos_h[t].counts.size(); ++d) {
                if (wlos_h[t].counts[d] > 0) {
                    std::fprintf(fh, "%s,%s,%s,W-Loss,%zu,%lld\n", category.c_str(), name.c_str(), side, d, (long long)wlos_h[t].counts[d]);
                }
            }
        }
    }
};

void export_all_csv(const fs::path& dir) {
    std::FILE* fs_out = std::fopen((dir / "summary.csv").string().c_str(), "w");
    std::FILE* fh_out = std::fopen((dir / "histograms.csv").string().c_str(), "w");
    if (!fs_out || !fh_out) { std::perror("fopen csv"); std::abort(); }
    std::fprintf(fs_out, "category,endgame,side,total,w_win,draw,w_loss,w_win_pct,draw_pct,w_loss_pct,forcing_n,forcing_med,forcing_p95,forcing_max,forcing_leq150_pct,wwin_med,wwin_max,wloss_med,wloss_max\n");
    std::fprintf(fh_out, "category,endgame,side,outcome,ply,count\n");

    auto active_wp = [](int sq) { int r = sq / COLS; return r >= 2 && r <= 8; };
    auto active_bp = [](int sq) { int r = sq / COLS; return r >= 1 && r <= 7; };

    auto is_legal_tb3 = [](PieceType pt, int sk, int sp, int wk, int t) {
        if (pt != PT_Q && K_ADJ[sk][wk]) return false;
        if (t == WHITE) {
            if (pt == PT_Q) {
                if (piece_attacks(PT_K, WHITE, sk, wk, !on_rank0(sk) && on_rank0(sp), sp) ||
                    piece_attacks(PT_Q, WHITE, sp, wk, !on_rank0(sp) && on_rank0(sk), sk)) return false;
            } else {
                if (K_ADJ[sk][wk] || piece_attacks(pt, WHITE, sp, wk, false, sk)) return false;
            }
        }
        return true;
    };

    auto is_legal_3v1 = [](PieceType a, PieceType b, int wk, int p1, int p2, int bk, int t) {
        if (a != PT_Q && K_ADJ[wk][bk]) return false;
        if (t == WHITE) {
            if (a == PT_Q) {
                if (piece_attacks(PT_K, WHITE, wk, bk, !on_rank0(wk) && on_rank0(p1), p1, p2) ||
                    piece_attacks(PT_Q, WHITE, p1, bk, !on_rank0(p1) && on_rank0(wk), wk, p2) ||
                    piece_attacks(b, WHITE, p2, bk, false, wk, p1)) return false;
            } else {
                if (K_ADJ[wk][bk] ||
                    piece_attacks(a, WHITE, p1, bk, false, wk, p2) ||
                    piece_attacks(b, WHITE, p2, bk, false, wk, p1)) return false;
            }
        }
        return true;
    };

    auto is_legal_2v2 = [](PieceType a, PieceType b, int wk, int wa, int bk, int bb, int t) {
        if (t == WHITE) {
            if (b == PT_Q) return true;
            if (a == PT_Q) {
                return !(piece_attacks(PT_K, WHITE, wk, bk, !on_rank0(wk) && on_rank0(wa), wa, bb) ||
                         piece_attacks(PT_Q, WHITE, wa, bk, !on_rank0(wa) && on_rank0(wk), wk, bb));
            }
            return !(K_ADJ[wk][bk] || piece_attacks(a, WHITE, wa, bk, false, wk, bb));
        } else {
            if (a == PT_Q) return true;
            if (b == PT_Q) {
                return !(piece_attacks(PT_K, BLACK, bk, wk, !on_rank9(bk) && on_rank9(bb), bb, wa) ||
                         piece_attacks(PT_Q, BLACK, bb, wk, !on_rank9(bb) && on_rank9(bk), bk, wa));
            }
            return !(K_ADJ[wk][bk] || piece_attacks(b, BLACK, bb, wk, false, bk, wa));
        }
    };

    // 1) 8 Three-piece endgames
    for (PieceType pt : ALL8_TYPES) {
        MmtbTable tb;
        tb.load_full(dir / tb_filename(true, false, pt, PT_NONE));
        std::string ename = std::string("K+") + pt_char(pt) + " vs K";
        if (pt == PT_Q) ename = "K+Q (dual royal) vs K";
        StatBundle sb{"3-piece", ename};
        for (int sk = 0; sk < S; ++sk) {
            for (int sp = 0; sp < S; ++sp) {
                if (sk == sp) continue;
                if (pt == PT_P && !active_wp(sp)) continue;
                for (int wk = 0; wk < S; ++wk) {
                    if (wk == sk || wk == sp) continue;
                    for (int t = 0; t < 2; ++t) {
                        if (!is_legal_tb3(pt, sk, sp, wk, t)) continue;
                        auto [r, d] = tb.lookup_tb3(sk, sp, wk, t);
                        sb.record(t, r, d, 1);
                    }
                }
            }
        }
        sb.write_csv(fs_out, fh_out);
    }

    // 2) 35 Three-vs-One endgames (splits KBB_K into same color and opp color)
    for (size_t ia = 0; ia < 8; ++ia) {
        for (size_t ib = ia; ib < 8; ++ib) {
            PieceType a = ALL8_TYPES[ia], b = ALL8_TYPES[ib];
            if (a == PT_Q && b == PT_Q) continue;
            MmtbTable tb;
            tb.load_full(dir / tb_filename(false, true, a, b));
            bool has_y = !(a == PT_Q || a == PT_P || b == PT_P);
            int wk_n = has_y ? 25 : 50;

            if (a == PT_B && b == PT_B) {
                StatBundle sb_same{"4-piece 3v1", "K+2B (same color) vs K"};
                StatBundle sb_opp{"4-piece 3v1", "K+2B (opposite colors) vs K"};
                for (int wi = 0; wi < wk_n; ++wi) {
                    int wk = has_y ? QUAD_SQ[wi] : HALF_SQ[wi];
                    int mx = ((wk % COLS) < (HALF_COLS - 1)) ? 2 : 1;
                    int mult = mx * (has_y ? 2 : 1);
                    for (int pc = 0; pc < S * (S - 1) / 2; ++pc) {
                        int p1 = PAIR90_A[pc], p2 = PAIR90_B[pc];
                        if (p1 == wk || p2 == wk) continue;
                        bool same_c = (is_dark(p1) == is_dark(p2));
                        for (int bk = 0; bk < S; ++bk) {
                            if (bk == wk || bk == p1 || bk == p2) continue;
                            for (int t = 0; t < 2; ++t) {
                                if (!is_legal_3v1(a, b, wk, p1, p2, bk, t)) continue;
                                uint64_t idx = uint64_t(t) * tb.half_states + (uint64_t(wi) * (S * (S - 1) / 2) + pc) * S + bk;
                                (same_c ? sb_same : sb_opp).record(t, tb.res[idx], tb.dist[idx], mult);
                            }
                        }
                    }
                }
                sb_same.write_csv(fs_out, fh_out);
                sb_opp.write_csv(fs_out, fh_out);
            } else {
                std::string ename;
                if (a == b) ename = std::string("K+2") + pt_char(a) + " vs K";
                else ename = std::string("K+") + pt_char(a) + "+" + pt_char(b) + " vs K";
                StatBundle sb{"4-piece 3v1", ename};
                bool same = (a == b);
                bool p1p = (a == PT_P), p2p = (b == PT_P);
                int p1_sq = p1p ? PAWN_N : S;
                int p2_sq = p2p ? PAWN_N : S;
                int p1_off = p1p ? WP_MIN : 0;
                int p2_off = p2p ? WP_MIN : 0;
                uint64_t pcnt = same ? (p1p ? (PAWN_N * (PAWN_N - 1) / 2) : (S * (S - 1) / 2))
                                     : uint64_t(p1_sq) * p2_sq;
                for (int wi = 0; wi < wk_n; ++wi) {
                    int wk = has_y ? QUAD_SQ[wi] : HALF_SQ[wi];
                    int mx = ((wk % COLS) < (HALF_COLS - 1)) ? 2 : 1;
                    int mult = mx * (has_y ? 2 : 1);
                    for (uint64_t pc = 0; pc < pcnt; ++pc) {
                        int p1 = 0, p2 = 0;
                        if (same) {
                            p1 = (p1p ? PAIR72_A[pc] + WP_MIN : PAIR90_A[pc]);
                            p2 = (p1p ? PAIR72_B[pc] + WP_MIN : PAIR90_B[pc]);
                        } else {
                            p1 = static_cast<int>(pc / p2_sq) + p1_off;
                            p2 = static_cast<int>(pc % p2_sq) + p2_off;
                            if (p1 == p2) continue;
                        }
                        if (p1 == wk || p2 == wk) continue;
                        if (p1p && !active_wp(p1)) continue;
                        if (p2p && !active_wp(p2)) continue;
                        for (int bk = 0; bk < S; ++bk) {
                            if (bk == wk || bk == p1 || bk == p2) continue;
                            for (int t = 0; t < 2; ++t) {
                                if (!is_legal_3v1(a, b, wk, p1, p2, bk, t)) continue;
                                uint64_t idx = uint64_t(t) * tb.half_states + (uint64_t(wi) * pcnt + pc) * S + bk;
                                sb.record(t, tb.res[idx], tb.dist[idx], mult);
                            }
                        }
                    }
                }
                sb.write_csv(fs_out, fh_out);
            }
        }
    }

    // 3) 36 Two-vs-Two endgames
    for (size_t ia = 0; ia < 8; ++ia) {
        for (size_t ib = ia; ib < 8; ++ib) {
            PieceType a = ALL8_TYPES[ia], b = ALL8_TYPES[ib];
            MmtbTable tb;
            tb.load_full(dir / tb_filename(false, false, a, b));
            std::string ename = std::string("K+") + pt_char(a) + " vs K+" + pt_char(b);
            StatBundle sb{"4-piece 2v2", ename};
            bool has_y = !(a == PT_Q || b == PT_Q || a == PT_P || b == PT_P);
            int wk_n = has_y ? 25 : 50;
            int p1_sq = (a == PT_P) ? PAWN_N : S;
            int p2_sq = (b == PT_P) ? PAWN_N : S;
            int p1_off = (a == PT_P) ? WP_MIN : 0;

            for (int wi = 0; wi < wk_n; ++wi) {
                int wk = has_y ? QUAD_SQ[wi] : HALF_SQ[wi];
                int mx = ((wk % COLS) < (HALF_COLS - 1)) ? 2 : 1;
                int mult = mx * (has_y ? 2 : 1);
                for (int i1 = 0; i1 < p1_sq; ++i1) {
                    int wa = i1 + p1_off;
                    if (wa == wk) continue;
                    if (a == PT_P && !active_wp(wa)) continue;
                    for (int i2 = 0; i2 < p2_sq; ++i2) {
                        int bb = i2;
                        if (bb == wk || bb == wa) continue;
                        if (b == PT_P && !active_bp(bb)) continue;
                        for (int bk = 0; bk < S; ++bk) {
                            if (bk == wk || bk == wa || bk == bb) continue;
                            for (int t = 0; t < 2; ++t) {
                                if (!is_legal_2v2(a, b, wk, wa, bk, bb, t)) continue;
                                auto [r, d] = tb.lookup_2v2(wk, wa, bk, bb, t);
                                sb.record(t, r, d, mult);
                            }
                        }
                    }
                }
            }
            sb.write_csv(fs_out, fh_out);
        }
    }

    std::fclose(fs_out);
    std::fclose(fh_out);
    std::printf("[EXPORT] Wrote %s and %s\n", (dir / "summary.csv").string().c_str(), (dir / "histograms.csv").string().c_str());
}

void export_dtz_csv(const fs::path& dir) {
    std::FILE* out = std::fopen((dir / "dtz_summary.csv").string().c_str(), "w");
    if (!out) { std::perror("fopen dtz_summary.csv"); std::abort(); }
    std::fprintf(out, "category,endgame,side,forcing_n,dtz_med,dtz_p95,dtz_max,dtz_leq150_pct,gt150_count\n");

    auto active_wp = [](int sq) { int r = sq / COLS; return r >= 2 && r <= 8; };
    auto active_bp = [](int sq) { int r = sq / COLS; return r >= 1 && r <= 7; };

    auto is_legal_tb3 = [](PieceType pt, int sk, int sp, int wk, int t) {
        if (pt != PT_Q && K_ADJ[sk][wk]) return false;
        if (t == WHITE) {
            if (pt == PT_Q) {
                if (piece_attacks(PT_K, WHITE, sk, wk, !on_rank0(sk) && on_rank0(sp), sp) ||
                    piece_attacks(PT_Q, WHITE, sp, wk, !on_rank0(sp) && on_rank0(sk), sk)) return false;
            } else {
                if (K_ADJ[sk][wk] || piece_attacks(pt, WHITE, sp, wk, false, sk)) return false;
            }
        }
        return true;
    };

    auto is_legal_3v1 = [](PieceType a, PieceType b, int wk, int p1, int p2, int bk, int t) {
        if (a != PT_Q && K_ADJ[wk][bk]) return false;
        if (t == WHITE) {
            if (a == PT_Q) {
                if (piece_attacks(PT_K, WHITE, wk, bk, !on_rank0(wk) && on_rank0(p1), p1, p2) ||
                    piece_attacks(PT_Q, WHITE, p1, bk, !on_rank0(p1) && on_rank0(wk), wk, p2) ||
                    piece_attacks(b, WHITE, p2, bk, false, wk, p1)) return false;
            } else {
                if (K_ADJ[wk][bk] ||
                    piece_attacks(a, WHITE, p1, bk, false, wk, p2) ||
                    piece_attacks(b, WHITE, p2, bk, false, wk, p1)) return false;
            }
        }
        return true;
    };

    auto is_legal_2v2 = [](PieceType a, PieceType b, int wk, int wa, int bk, int bb, int t) {
        if (t == WHITE) {
            if (b == PT_Q) return true;
            if (a == PT_Q) {
                return !(piece_attacks(PT_K, WHITE, wk, bk, !on_rank0(wk) && on_rank0(wa), wa, bb) ||
                         piece_attacks(PT_Q, WHITE, wa, bk, !on_rank0(wa) && on_rank0(wk), wk, bb));
            }
            return !(K_ADJ[wk][bk] || piece_attacks(a, WHITE, wa, bk, false, wk, bb));
        } else {
            if (a == PT_Q) return true;
            if (b == PT_Q) {
                return !(piece_attacks(PT_K, BLACK, bk, wk, !on_rank9(bk) && on_rank9(bb), bb, wa) ||
                         piece_attacks(PT_Q, BLACK, bb, wk, !on_rank9(bb) && on_rank9(bk), bk, wa));
            }
            return !(K_ADJ[wk][bk] || piece_attacks(b, BLACK, bb, wk, false, bk, wa));
        }
    };

    auto write_bundle = [&](const char* cat, const std::string& ename, DistHist h[2]) {
        for (int t = 0; t < 2; ++t) {
            int64_t gt150 = h[t].total - h[t].leq_150;
            std::fprintf(out, "%s,%s,%s,%lld,%d,%d,%d,%.6f,%lld\n",
                         cat, ename.c_str(), (t == WHITE) ? "White" : "Black",
                         (long long)h[t].total, h[t].median(), h[t].p95(), h[t].max_ply, h[t].pct_150(), (long long)gt150);
        }
    };

    // 1) KP_K
    {
        MmtbTable tb, dtb;
        tb.load_full(dir / tb_filename(true, false, PT_P, PT_NONE));
        dtb.load_dtz_full(dir / dtz_filename(true, false, PT_P, PT_NONE));
        DistHist h[2];
        for (int sk = 0; sk < S; ++sk) {
            for (int sp = 0; sp < S; ++sp) {
                if (sk == sp || !active_wp(sp)) continue;
                for (int wk = 0; wk < S; ++wk) {
                    if (wk == sk || wk == sp) continue;
                    for (int t = 0; t < 2; ++t) {
                        if (!is_legal_tb3(PT_P, sk, sp, wk, t)) continue;
                        auto [r, d] = tb.lookup_tb3(sk, sp, wk, t);
                        if (r != DRAW) h[t].add(dtb.lookup_tb3_dtz(sk, sp, wk, t), 1);
                    }
                }
            }
        }
        write_bundle("3-piece", "K+P vs K", h);
    }

    // 2) 35 Three-vs-One endgames
    for (size_t ia = 0; ia < 8; ++ia) {
        for (size_t ib = ia; ib < 8; ++ib) {
            PieceType a = ALL8_TYPES[ia], b = ALL8_TYPES[ib];
            if (a == PT_Q && b == PT_Q) continue;
            MmtbTable tb, dtb;
            tb.load_full(dir / tb_filename(false, true, a, b));
            dtb.load_dtz_full(dir / dtz_filename(false, true, a, b));
            bool has_y = !(a == PT_Q || a == PT_P || b == PT_P);
            int wk_n = has_y ? 25 : 50;

            if (a == PT_B && b == PT_B) {
                DistHist hs[2], ho[2];
                for (int wi = 0; wi < wk_n; ++wi) {
                    int wk = has_y ? QUAD_SQ[wi] : HALF_SQ[wi];
                    int mult = (((wk % COLS) < (HALF_COLS - 1)) ? 2 : 1) * (has_y ? 2 : 1);
                    for (int pc = 0; pc < S * (S - 1) / 2; ++pc) {
                        int p1 = PAIR90_A[pc], p2 = PAIR90_B[pc];
                        if (p1 == wk || p2 == wk) continue;
                        bool same_c = (is_dark(p1) == is_dark(p2));
                        for (int bk = 0; bk < S; ++bk) {
                            if (bk == wk || bk == p1 || bk == p2) continue;
                            for (int t = 0; t < 2; ++t) {
                                if (!is_legal_3v1(a, b, wk, p1, p2, bk, t)) continue;
                                uint64_t idx = uint64_t(t) * tb.half_states + (uint64_t(wi) * (S * (S - 1) / 2) + pc) * S + bk;
                                if (tb.res[idx] != DRAW) (same_c ? hs : ho)[t].add(dtb.dist[idx], mult);
                            }
                        }
                    }
                }
                write_bundle("4-piece 3v1", "K+2B (same color) vs K", hs);
                write_bundle("4-piece 3v1", "K+2B (opposite colors) vs K", ho);
            } else {
                std::string ename = (a == b) ? (std::string("K+2") + pt_char(a) + " vs K")
                                             : (std::string("K+") + pt_char(a) + "+" + pt_char(b) + " vs K");
                DistHist h[2];
                bool same = (a == b), p1p = (a == PT_P), p2p = (b == PT_P);
                int p1_sq = p1p ? PAWN_N : S, p2_sq = p2p ? PAWN_N : S;
                int p1_off = p1p ? WP_MIN : 0, p2_off = p2p ? WP_MIN : 0;
                uint64_t pcnt = same ? (p1p ? (PAWN_N * (PAWN_N - 1) / 2) : (S * (S - 1) / 2))
                                     : uint64_t(p1_sq) * p2_sq;
                for (int wi = 0; wi < wk_n; ++wi) {
                    int wk = has_y ? QUAD_SQ[wi] : HALF_SQ[wi];
                    int mult = (((wk % COLS) < (HALF_COLS - 1)) ? 2 : 1) * (has_y ? 2 : 1);
                    for (uint64_t pc = 0; pc < pcnt; ++pc) {
                        int p1 = 0, p2 = 0;
                        if (same) {
                            p1 = (p1p ? PAIR72_A[pc] + WP_MIN : PAIR90_A[pc]);
                            p2 = (p1p ? PAIR72_B[pc] + WP_MIN : PAIR90_B[pc]);
                        } else {
                            p1 = static_cast<int>(pc / p2_sq) + p1_off;
                            p2 = static_cast<int>(pc % p2_sq) + p2_off;
                            if (p1 == p2) continue;
                        }
                        if (p1 == wk || p2 == wk) continue;
                        if (p1p && !active_wp(p1)) continue;
                        if (p2p && !active_wp(p2)) continue;
                        for (int bk = 0; bk < S; ++bk) {
                            if (bk == wk || bk == p1 || bk == p2) continue;
                            for (int t = 0; t < 2; ++t) {
                                if (!is_legal_3v1(a, b, wk, p1, p2, bk, t)) continue;
                                uint64_t idx = uint64_t(t) * tb.half_states + (uint64_t(wi) * pcnt + pc) * S + bk;
                                if (tb.res[idx] != DRAW) h[t].add(dtb.dist[idx], mult);
                            }
                        }
                    }
                }
                write_bundle("4-piece 3v1", ename, h);
            }
        }
    }

    // 3) 36 Two-vs-Two endgames
    for (size_t ia = 0; ia < 8; ++ia) {
        for (size_t ib = ia; ib < 8; ++ib) {
            PieceType a = ALL8_TYPES[ia], b = ALL8_TYPES[ib];
            MmtbTable tb, dtb;
            tb.load_full(dir / tb_filename(false, false, a, b));
            dtb.load_dtz_full(dir / dtz_filename(false, false, a, b));
            std::string ename = std::string("K+") + pt_char(a) + " vs K+" + pt_char(b);
            DistHist h[2];
            bool has_y = !(a == PT_Q || b == PT_Q || a == PT_P || b == PT_P);
            int wk_n = has_y ? 25 : 50;
            int p1_sq = (a == PT_P) ? PAWN_N : S, p2_sq = (b == PT_P) ? PAWN_N : S;
            int p1_off = (a == PT_P) ? WP_MIN : 0;

            for (int wi = 0; wi < wk_n; ++wi) {
                int wk = has_y ? QUAD_SQ[wi] : HALF_SQ[wi];
                int mult = (((wk % COLS) < (HALF_COLS - 1)) ? 2 : 1) * (has_y ? 2 : 1);
                for (int i1 = 0; i1 < p1_sq; ++i1) {
                    int wa = i1 + p1_off;
                    if (wa == wk) continue;
                    if (a == PT_P && !active_wp(wa)) continue;
                    for (int i2 = 0; i2 < p2_sq; ++i2) {
                        int bb = i2;
                        if (bb == wk || bb == wa) continue;
                        if (b == PT_P && !active_bp(bb)) continue;
                        for (int bk = 0; bk < S; ++bk) {
                            if (bk == wk || bk == wa || bk == bb) continue;
                            for (int t = 0; t < 2; ++t) {
                                if (!is_legal_2v2(a, b, wk, wa, bk, bb, t)) continue;
                                auto [r, d] = tb.lookup_2v2(wk, wa, bk, bb, t);
                                if (r != DRAW) h[t].add(dtb.lookup_2v2_dtz(wk, wa, bk, bb, t), mult);
                            }
                        }
                    }
                }
            }
            write_bundle("4-piece 2v2", ename, h);
        }
    }

    std::fclose(out);
    std::printf("[EXPORT DTZ] Wrote %s\n", (dir / "dtz_summary.csv").string().c_str());
}

// =========================================================================
// Fast Cold FEN Prober (--probe "<FEN>")
// =========================================================================
struct PosPiece { int side; PieceType pt; int sq; };

struct ParsedFEN {
    std::vector<PosPiece> pcs;
    int turn = WHITE;
};

ParsedFEN parse_fen(const std::string& fen) {
    ParsedFEN out;
    int rank = ROWS - 1, file = 0;
    size_t i = 0;
    while (i < fen.size() && fen[i] != ' ') {
        char c = fen[i++];
        if (c == '/') { --rank; file = 0; }
        else if (c >= '1' && c <= '9') { file += (c - '0'); }
        else {
            PieceType pt = char_to_pt(c);
            if (pt == PT_NONE) { std::fprintf(stderr, "Bad FEN piece %c\n", c); std::abort(); }
            int side = (c >= 'A' && c <= 'Z') ? WHITE : BLACK;
            out.pcs.push_back({side, pt, rank * COLS + file});
            ++file;
        }
    }
    while (i < fen.size() && fen[i] == ' ') ++i;
    if (i < fen.size() && fen[i] == 'b') out.turn = BLACK;
    return out;
}

const char* wdl_str(int8_t r) {
    if (r == WIN) return "WIN";
    if (r == LOSS) return "LOSS";
    if (r == DRAW) return "DRAW";
    return "INVALID";
}

struct ProbeFullResult {
    int8_t wdl = DRAW;
    int16_t dtm = -1;
    int16_t dtz = -1;
};

// Cold-probe any 3-piece or 4-piece position from .mmtb (+ .mmdtz) on disk (reads ONLY 1 block each!)
ProbeFullResult cold_probe_pos(const fs::path& dir, const ParsedFEN& pos) {
    std::vector<PosPiece> wp, bp;
    for (const auto& pc : pos.pcs) (pc.side == WHITE ? wp : bp).push_back(pc);
    if (wp.empty() || bp.empty()) { std::fprintf(stderr, "Both sides need a royal\n"); std::abort(); }

    int n = (int)pos.pcs.size();
    if (n == 2) return {DRAW, -1, -1}; // K vs K draw

    // Find royals: if a side has K+Q, K is royal_k, Q is piece_p; if sole K or Q, treat as lone K (PT_K)
    auto split_side = [](const std::vector<PosPiece>& list, int& ksq, PieceType& opt, int& osq) {
        int r_k = -1, r_q = -1, other = -1;
        PieceType opt2 = PT_NONE;
        for (const auto& pc : list) {
            if (pc.pt == PT_K) r_k = pc.sq;
            else if (pc.pt == PT_Q) r_q = pc.sq;
            else { other = pc.sq; opt2 = pc.pt; }
        }
        if (list.size() == 1) {
            ksq = (r_k >= 0) ? r_k : r_q;
            opt = PT_NONE; osq = -1;
        } else if (list.size() == 2 && r_k >= 0 && r_q >= 0) {
            ksq = r_k; opt = PT_Q; osq = r_q;
        } else if (list.size() == 2) {
            ksq = (r_k >= 0) ? r_k : r_q;
            opt = opt2; osq = other;
        }
    };

    auto probe_both = [&](const fs::path& tb_path, const fs::path& dtz_path, bool dtz_eq_dtm, uint64_t idx) -> ProbeFullResult {
        MmtbHeader h{};
        auto [r, d] = MmtbTable::probe_block(tb_path, h, idx);
        if (r == DRAW) return {DRAW, -1, -1};
        if (dtz_eq_dtm) return {r, d, d};
        int16_t z = -1;
        if (!dtz_path.empty() && fs::exists(dtz_path)) {
            MmtbHeader dh{};
            z = MmtbTable::probe_dtz_block(dtz_path, dh, idx);
        }
        return {r, d, z};
    };

    if (n == 3) {
        bool w_strong = (wp.size() == 2);
        int sk, sp, ok, t = pos.turn;
        PieceType pt = PT_NONE;
        if (w_strong) { split_side(wp, sk, pt, sp); ok = bp[0].sq; }
        else { split_side(bp, sk, pt, sp); ok = wp[0].sq; sk = FLIP_Y[sk]; sp = FLIP_Y[sp]; ok = FLIP_Y[ok]; t = 1 - t; }
        uint64_t idx = uint64_t(t) * (uint64_t(S) * S * S) + ((uint64_t(sk) * S + sp) * S + ok);
        return probe_both(dir / tb_filename(true, false, pt, PT_NONE),
                          (pt == PT_P) ? (dir / dtz_filename(true, false, pt, PT_NONE)) : fs::path{},
                          pt != PT_P, idx);
    }

    if (n == 4 && wp.size() == 2 && bp.size() == 2) {
        int wk, wa, bk, bb;
        PieceType wpt = PT_NONE, bpt = PT_NONE;
        split_side(wp, wk, wpt, wa);
        split_side(bp, bk, bpt, bb);
        int turn = pos.turn;
        PieceType ca = wpt, cb = bpt;
        if (wpt > bpt || (wpt == bpt && turn == BLACK)) {
            int nwk = FLIP_Y[bk], nwa = FLIP_Y[bb], nbk = FLIP_Y[wk], nbb = FLIP_Y[wa];
            wk = nwk; wa = nwa; bk = nbk; bb = nbb;
            ca = bpt; cb = wpt;
            turn = 1 - turn;
        }
        if (ca == PT_P && (wa < WP_MIN || wa > WP_MAX)) { std::fprintf(stderr, "Unreachable WP sq %d\n", wa); std::abort(); }
        if (cb == PT_P && (bb < BP_MIN || bb > BP_MAX)) { std::fprintf(stderr, "Unreachable BP sq %d\n", bb); std::abort(); }
        if ((wk % COLS) >= HALF_COLS) { wk = FLIP_X[wk]; wa = FLIP_X[wa]; bk = FLIP_X[bk]; bb = FLIP_X[bb]; }
        bool has_y = !(ca == PT_Q || cb == PT_Q || ca == PT_P || cb == PT_P);
        if (has_y && (wk / COLS) >= HALF_ROWS) { wk = FLIP_Y[wk]; wa = FLIP_Y[wa]; bk = FLIP_Y[bk]; bb = FLIP_Y[bb]; }
        int wk_id = has_y ? QUAD_ID[wk] : HALF_ID[wk];
        int p1_sq = (ca == PT_P) ? PAWN_N : S;
        int p2_sq = (cb == PT_P) ? PAWN_N : S;
        int p1_id = (ca == PT_P) ? (wa - WP_MIN) : wa;
        int p2_id = bb;
        int wk_n = has_y ? 25 : 50;
        uint64_t half_n = uint64_t(wk_n) * p1_sq * p2_sq * S;
        uint64_t local = (((uint64_t(wk_id) * p1_sq + p1_id) * p2_sq + p2_id) * S) + bk;
        uint64_t idx = uint64_t(turn) * half_n + local;
        return probe_both(dir / tb_filename(false, false, ca, cb),
                          dir / dtz_filename(false, false, ca, cb),
                          false, idx);
    }

    if (n == 4 && (wp.size() == 3 || bp.size() == 3)) {
        bool w_strong = (wp.size() == 3);
        const auto& slist = w_strong ? wp : bp;
        const auto& wlist = w_strong ? bp : wp;
        int ok = wlist[0].sq;
        int sk = -1, p1 = -1, p2 = -1;
        PieceType a = PT_NONE, b = PT_NONE;
        int r_k = -1, r_q = -1;
        std::vector<std::pair<PieceType, int>> minors;
        for (const auto& pc : slist) {
            if (pc.pt == PT_K) r_k = pc.sq;
            else if (pc.pt == PT_Q) r_q = pc.sq;
            else minors.push_back({pc.pt, pc.sq});
        }
        if (r_k >= 0 && r_q >= 0 && minors.size() == 1) {
            sk = r_k; a = PT_Q; p1 = r_q; b = minors[0].first; p2 = minors[0].second;
        } else {
            sk = (r_k >= 0) ? r_k : r_q;
            if (minors[0].first > minors[1].first) std::swap(minors[0], minors[1]);
            a = minors[0].first; p1 = minors[0].second;
            b = minors[1].first; p2 = minors[1].second;
        }
        int turn = pos.turn;
        if (!w_strong) {
            sk = FLIP_Y[sk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; ok = FLIP_Y[ok];
            turn = 1 - turn;
        }
        if (a == PT_P && (p1 < WP_MIN || p1 > WP_MAX)) { std::fprintf(stderr, "Unreachable WP sq %d\n", p1); std::abort(); }
        if (b == PT_P && (p2 < WP_MIN || p2 > WP_MAX)) { std::fprintf(stderr, "Unreachable WP sq %d\n", p2); std::abort(); }
        if ((sk % COLS) >= HALF_COLS) { sk = FLIP_X[sk]; p1 = FLIP_X[p1]; p2 = FLIP_X[p2]; ok = FLIP_X[ok]; }
        bool has_y = !(a == PT_Q || a == PT_P || b == PT_P);
        if (has_y && (sk / COLS) >= HALF_ROWS) { sk = FLIP_Y[sk]; p1 = FLIP_Y[p1]; p2 = FLIP_Y[p2]; ok = FLIP_Y[ok]; }
        int wk_id = has_y ? QUAD_ID[sk] : HALF_ID[sk];
        int wk_n = has_y ? 25 : 50;
        bool same = (a == b);
        uint64_t pcnt = 0, pc = 0;
        if (same) {
            if (a == PT_P) { pcnt = PAWN_N * (PAWN_N - 1) / 2; pc = PAIR72_IDX[p1 - WP_MIN][p2 - WP_MIN]; }
            else { pcnt = S * (S - 1) / 2; pc = PAIR90_IDX[p1][p2]; }
        } else {
            int p1_sq = (a == PT_P) ? PAWN_N : S;
            int p2_sq = (b == PT_P) ? PAWN_N : S;
            pcnt = uint64_t(p1_sq) * p2_sq;
            int i1 = (a == PT_P) ? (p1 - WP_MIN) : p1;
            int i2 = (b == PT_P) ? (p2 - WP_MIN) : p2;
            pc = uint64_t(i1) * p2_sq + i2;
        }
        uint64_t half_n = uint64_t(wk_n) * pcnt * S;
        uint64_t local = (uint64_t(wk_id) * pcnt + pc) * S + ok;
        uint64_t idx = uint64_t(turn) * half_n + local;
        return probe_both(dir / tb_filename(false, true, a, b),
                          dir / dtz_filename(false, true, a, b),
                          false, idx);
    }
    std::fprintf(stderr, "Unsupported piece count %d\n", n);
    std::abort();
}

void apply_throttling(bool low_priority, bool ecores) {
#ifdef _WIN32
    if (low_priority) {
        BOOL ok = SetPriorityClass(GetCurrentProcess(), IDLE_PRIORITY_CLASS);
        std::printf("[THROTTLE] SetPriorityClass(IDLE): %s\n", ok ? "OK" : "FAILED");
    }
    if (ecores) {
        DWORD_PTR procMask = 0, sysMask = 0;
        if (GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask)) {
            DWORD_PTR emask = sysMask & ~DWORD_PTR(0xFFFFULL);
            if (emask != 0) {
                BOOL ok = SetProcessAffinityMask(GetCurrentProcess(), emask);
                std::printf("[THROTTLE] SetProcessAffinityMask(0x%llx -> E-cores 0x%llx): %s\n",
                            (unsigned long long)sysMask, (unsigned long long)emask, ok ? "OK" : "FAILED");
            } else {
                std::printf("[THROTTLE] No E-core mask beyond CPU 0..15 in sysMask=0x%llx; keeping default\n",
                            (unsigned long long)sysMask);
            }
        }
    }
    std::fflush(stdout);
#else
    (void)low_priority;
    (void)ecores;
#endif
}

int main(int argc, char** argv) {
    init_tables();
    std::string mode;
    std::string fen_arg;
    fs::path dir = "d:/Entertainment/mmchess-4/tablebases";
    int stage = -1;
    int jobs = 4;
    bool force = false;
    bool low_priority = false;
    bool ecores = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--build") mode = "build";
        else if (a == "--build-dtz") mode = "build-dtz";
        else if (a == "--export-csv") mode = "export";
        else if (a == "--export-dtz-csv") mode = "export-dtz";
        else if (a == "--probe" && i + 1 < argc) { mode = "probe"; fen_arg = argv[++i]; }
        else if (a == "--stage" && i + 1 < argc) stage = std::atoi(argv[++i]);
        else if (a == "--all") stage = -1;
        else if (a == "--jobs" && i + 1 < argc) jobs = std::atoi(argv[++i]);
        else if (a == "--dir" && i + 1 < argc) dir = argv[++i];
        else if (a == "--force") force = true;
        else if (a == "--low-priority") low_priority = true;
        else if (a == "--ecores") ecores = true;
    }
    fs::create_directories(dir);

    if (mode == "build") {
        apply_throttling(low_priority, ecores);
        if (stage >= 0 && stage <= 6) build_stage(stage, jobs, dir, force);
        else {
            build_stage(0, 1, dir, force);
            build_stage(1, jobs, dir, force);
            build_stage(2, std::min(jobs, 2), dir, force);
            build_stage(3, 1, dir, force);
            build_stage(4, jobs, dir, force);
            build_stage(5, std::min(jobs, 2), dir, force);
            build_stage(6, 1, dir, force);
        }
    } else if (mode == "build-dtz") {
        apply_throttling(low_priority, ecores);
        build_dtz_all(jobs, dir, force);
    } else if (mode == "export") {
        apply_throttling(low_priority, ecores);
        export_all_csv(dir);
    } else if (mode == "export-dtz") {
        apply_throttling(low_priority, ecores);
        export_dtz_csv(dir);
    } else if (mode == "probe") {
        auto t0 = std::chrono::steady_clock::now();
        ParsedFEN pf = parse_fen(fen_arg);
        ProbeFullResult res = cold_probe_pos(dir, pf);
        double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::printf("FEN: %s\n", fen_arg.c_str());
        std::printf("Result: %s | DTM: %d plies | DTZ: %d plies | Probe time: %.3f ms\n",
                    wdl_str(res.wdl), res.dtm, res.dtz, ms);
    } else {
        std::printf("Usage:\n"
                    "  mmtb_gen --build [--stage 0..6 | --all] [--jobs N] [--dir <dir>] [--force] [--low-priority] [--ecores]\n"
                    "  mmtb_gen --build-dtz [--jobs N] [--dir <dir>] [--force] [--low-priority] [--ecores]\n"
                    "  mmtb_gen --export-csv [--dir <dir>]\n"
                    "  mmtb_gen --export-dtz-csv [--dir <dir>] [--low-priority] [--ecores]\n"
                    "  mmtb_gen --probe \"<FEN>\" [--dir <dir>]\n");
    }
    return 0;
}
