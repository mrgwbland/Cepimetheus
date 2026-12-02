#include "eval.h"
#include "eval_helpers.h"
#include "endgame.h"
#include "movegen.h"
#include "zobrist.h"
#include "tt.h"
#include <stdio.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <omp.h>

int base_piece_values_mg[6] = {
    1000, 2110, 2740, 2955, 6820, 0};

int piece_values_mg[6] = {
    1000, 2110, 2740, 2955, 6820, 0};

int base_piece_values_eg[6] = {
    1000, 3850, 3475, 6480, 11570, 0};

int piece_values_eg[6] = {
    1000, 3850, 3475, 6480, 11570, 0};

int eval_parameters_mg[NUM_EVAL_PARAMS] = {
    175, 220, 72, 494, 158, 17, 56, 0, 0, 34, 14, 0, 96, 288, 58, 44, 67, 64, 86, 211, 100, 84, 0, 66, 37, 169, 126, 146, 22, 19, 0, 42, 21, 9, 136};

int eval_parameters_eg[NUM_EVAL_PARAMS] = {
    105, 16, 103, 1025, 83, 114, 56, 41, 163, 0, 108, 88, 99, 86, 30, 40, 62, 105, 706, 0, 113, 1, 153, 16, 0, 112, 156, 0, 37, 7, 65, 141, 30, 0, 192};

int passed_pawn_rank_bonus_mg[6] = {
    0, 0, 0, 323, 527, 571};

int passed_pawn_rank_bonus_eg[6] = {
    0, 0, 360, 600, 1052, 1981};

int phalanx_pawn_rank_bonus_mg[6] = {
    0, 8, 31, 110, 514, 1061};

int phalanx_pawn_rank_bonus_eg[6] = {
    0, 42, 19, 144, 294, 486};

int piece_attack_weights_mg[5] = {
    36, 66, 53, 46, 63};

int piece_attack_weights_eg[5] = {
    0, 0, 0, 0, 0};

int piece_defense_weights_mg[5] = {
    23, 31, 19, 7, 0};

int piece_defense_weights_eg[5] = {
    124, 79, 235, 223, 172};

int check_bonus_mg[16] = {
    76, 478, 100, 870, 29, 55, 3, 60, 159, 353, 203, 571, 0, 57, 31, 102};

int check_bonus_eg[16] = {
    26, 52, 15, 0, 125, 162, 208, 234, 22, 140, 0, 98, 47, 162, 200, 349};

int endgame_contribution_weights[4] = {
    1490, 2470, 2665, 7500};

// Macros for parameter indices
// General
#define TEMPO_BONUS 0
#define PAWN_BLOCKING_PENALTY 1
#define HANGING_PIECE_STM_PENALTY 2
#define HANGING_PIECE_NSTM_PENALTY 3
// Pawn
#define DOUBLED_PAWN_PENALTY 4
#define ISOLATED_PAWN_PENALTY 5
#define PASSED_PAWN_FRIENDLY_KING_PROXIMITY 6
#define PASSED_PAWN_ENEMY_KING_PROXIMITY 7
#define PASSED_PAWN_SAFE_PATH 8
#define SPACE_BONUS 9
#define BACKWARD_PAWN_PENALTY 10
// Knight
#define KNIGHT_PAWN_COUNT_PENALTY 11
#define KNIGHT_MOBILITY_BONUS 12
#define KNIGHT_OUTPOST_BONUS 13
#define OUTPOST_MOVE_BONUS 14
#define KNIGHT_BAD_MOVE_PENALTY 15
// Bishop
#define BISHOP_CONTROL_BONUS 16
#define BISHOP_XRAY_CONTROL_BONUS 17
#define BISHOP_PAIR_BONUS 18
#define BISHOP_OUTPOST_BONUS 19
#define OCB_SCALE 20
#define BAD_BISHOP_PENALTY 21
#define BISHOP_ALIGNMENT_BONUS 22
// Rook
#define ROOK_CONTROL_BONUS 23
#define ROOK_XRAY_CONTROL_BONUS 24
#define ROOK_OPEN_FILE_BONUS 25
#define ROOK_HALF_OPEN_FILE_BONUS 26
#define ROOK_ALIGNMENT_BONUS 27
// Queen
#define QUEEN_CONTROL_BONUS 28
#define QUEEN_XRAY_CONTROL_BONUS 29
#define QUEEN_TROPISM_BONUS 30
#define QUEEN_ALIGNMENT_BONUS 31
// King
#define PAWN_SHIELD_PENALTY 32
#define KING_EXPOSURE_PENALTY 33
#define KING_CORNER_DISTANCE_BONUS 34

#define DARK_SQUARES 0xAA55AA55AA55AA55ULL
#define SECRET_QUEEN_BONUS 3000

static int current_materialism = 100;

void set_materialism(int materialism)
{
    if (materialism < 0)
        materialism = 0;
    if (materialism > 199)
        materialism = 199;
    if (current_materialism != materialism)
    {
        clear_pawn_table();
    }
    current_materialism = materialism;

    double mult;
    if (materialism <= 100)
    {
        mult = (double)materialism / 100.0;
    }
    else
    {
        mult = 100.0 / (200.0 - (double)materialism);
    }

    for (int i = 0; i < 6; ++i)
    {
        piece_values_mg[i] = (int)lround(base_piece_values_mg[i] * mult);
        piece_values_eg[i] = (int)lround(base_piece_values_eg[i] * mult);
    }
}

int get_materialism(void)
{
    return current_materialism;
}

// Central 3 files on the opposite side of the king (files D,E,F for queenside king; C,D,E for kingside king)
static const U64 king_sq_central_files[64] = {
    // Rank 1 (a1-d1: Queenside -> D,E,F; e1-h1: Kingside -> C,D,E)
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 2
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 3
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 4
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 5
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 6
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 7
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL,
    // Rank 8
    0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL, 0x3838383838383838ULL,
    0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL, 0x1C1C1C1C1C1C1C1CULL};

typedef struct
{
    int mg;
    int eg;
} Score;

static inline Score make_score(int mg, int eg)
{
    Score s = {mg, eg};
    return s;
}

// Apply a tunable parameter to the score
// Trace & Count are for tuning
static inline void score_param(Score *s, EvalTrace *trace, int param_idx, int count, bool is_white)
{
    int sign = is_white ? 1 : -1;
    s->mg += count * eval_parameters_mg[param_idx];
    s->eg += count * eval_parameters_eg[param_idx];
    if (__builtin_expect(trace != NULL, 0)) // "Expect" is a hint that trace == NULL (only used for tuning), good for branch prediction
    {
        trace->eval_param_counts_mg[param_idx] += (int16_t)(count * sign);
        trace->eval_param_counts_eg[param_idx] += (int16_t)(count * sign);
    }
}

// For when a feature parameter is a bonus in one phase and a penalty in the other
static inline void score_param_diff(Score *s, EvalTrace *trace, int param_idx, int count_mg, int count_eg, bool is_white)
{
    int sign = is_white ? 1 : -1;
    s->mg += count_mg * eval_parameters_mg[param_idx];
    s->eg += count_eg * eval_parameters_eg[param_idx];
    if (__builtin_expect(trace != NULL, 0))
    {
        trace->eval_param_counts_mg[param_idx] += (int16_t)(count_mg * sign);
        trace->eval_param_counts_eg[param_idx] += (int16_t)(count_eg * sign);
    }
}

static inline void record_king_ring_attacks(int type, int count,
                                            int *atk_mg, int *atk_eg,
                                            int16_t *trace_atk)
{
    if (atk_mg && atk_eg)
    {
        *atk_mg += piece_attack_weights_mg[type] * count;
        *atk_eg += piece_attack_weights_eg[type] * count;
    }
    if (__builtin_expect(trace_atk != NULL, 0))
    {
        trace_atk[type] += (int16_t)count;
    }
}

static inline void record_king_ring_defenses(int type, int count, bool is_hanging,
                                             int *def_mg, int *def_eg,
                                             int16_t *trace_def)
{
    if (is_hanging)
        return;
    if (def_mg && def_eg)
    {
        *def_mg += piece_defense_weights_mg[type] * count;
        *def_eg += piece_defense_weights_eg[type] * count;
    }
    if (__builtin_expect(trace_def != NULL, 0))
    {
        trace_def[type] += (int16_t)count;
    }
}

typedef struct
{
    U64 key;
    int mg;
    int eg;
    U64 white_passed_pawns;
    U64 black_passed_pawns;
    U64 white_outposts;
    U64 black_outposts;
    int eval_version;
} PawnEntry;

#define PAWN_TABLE_SIZE 32768
static _Thread_local PawnEntry pawn_table[PAWN_TABLE_SIZE];
static int current_eval_version = 1;

void clear_pawn_table(void)
{
    current_eval_version++;
    if (current_eval_version == 0)
    {
        current_eval_version = 1;
    }
    memset((void *)pawn_table, 0, sizeof(pawn_table));
}

static inline U64 pawn_mix_u64(U64 value)
{
    value ^= value >> 33;
    value *= 0xff51afd7ed558ccdULL;
    value ^= value >> 33;
    value *= 0xc4ceb9fe1a85ec53ULL;
    value ^= value >> 33;
    return value;
}

static inline U64 pawn_hash_combine(U64 hash, U64 value)
{
    hash ^= pawn_mix_u64(value + 0x9e3779b97f4a7c15ULL);
    hash *= 1099511628211ULL;
    return hash;
}

U64 board_pawn_key(const Board *board)
{
    U64 key = 1469598103934665603ULL;
    key = pawn_hash_combine(key, board->pieces[WHITE_PAWN]);
    key = pawn_hash_combine(key, board->pieces[BLACK_PAWN]);
    return key;
}
// Table to store the distance between two squares
// There exists many design choices that trade off compute or memory overhead (that should be experimented with at some point)
// This is a generic middle ground, usable for king corner distances, queen tropism and king-pp distance
static int manhattan_distance[64][64];
static U64 outpost_mask[2][64];
static bool outpost_eligible[2][64];
static bool eval_initialised = false;

static const U64 ranks_gt[8] = {
    0xFFFFFFFFFFFFFF00ULL,
    0xFFFFFFFFFFFF0000ULL,
    0xFFFFFFFFFF000000ULL,
    0xFFFFFFFF00000000ULL,
    0xFFFFFF0000000000ULL,
    0xFFFF000000000000ULL,
    0xFF00000000000000ULL,
    0x0000000000000000ULL};

static const U64 ranks_lt[8] = {
    0x0000000000000000ULL,
    0x00000000000000FFULL,
    0x000000000000FFFFULL,
    0x0000000000FFFFFFULL,
    0x00000000FFFFFFFFULL,
    0x000000FFFFFFFFFFULL,
    0x0000FFFFFFFFFFFFULL,
    0x00FFFFFFFFFFFFFFULL};

void init_eval(void)
{
    for (int sq1 = 0; sq1 < 64; ++sq1)
    {
        for (int sq2 = 0; sq2 < 64; ++sq2)
        {
            manhattan_distance[sq1][sq2] = abs(file_of(sq1) - file_of(sq2)) + abs(rank_of(sq1) - rank_of(sq2));
        }
    }

    for (int side = 0; side < 2; ++side)
    {
        for (int sq = 0; sq < 64; ++sq)
        {
            int rank = rank_of(sq);
            int file = file_of(sq);
            int rel_rank = (side == WHITE) ? rank : (7 - rank);

            if (rel_rank >= 3 && rel_rank <= 5)
            {
                outpost_eligible[side][sq] = true;
                U64 adj_files = 0;
                if (file > 0)
                    adj_files |= file_masks[file - 1];
                if (file < 7)
                    adj_files |= file_masks[file + 1];

                if (side == WHITE)
                {
                    outpost_mask[WHITE][sq] = adj_files & ranks_gt[rank];
                }
                else
                {
                    outpost_mask[BLACK][sq] = adj_files & ranks_lt[rank];
                }
            }
            else
            {
                outpost_eligible[side][sq] = false;
                outpost_mask[side][sq] = 0ULL;
            }
        }
    }

    current_eval_version++;
    endgame_init();
    update_endgame_weight_reciprocal();
    set_materialism(current_materialism);
    eval_initialised = true;
}

static inline U64 pawn_attacks_white(U64 pawns)
{
    return ((pawns & ~file_masks[0]) << 7) | ((pawns & ~file_masks[7]) << 9);
}

static inline U64 pawn_attacks_black(U64 pawns)
{
    return ((pawns & ~file_masks[0]) >> 9) | ((pawns & ~file_masks[7]) >> 7);
}

static inline U64 compute_outposts(U64 enemy_pawns, int side)
{
    U64 outposts = 0ULL;
    int start_rank = (side == WHITE) ? 3 : 2;
    int end_rank = (side == WHITE) ? 5 : 4;
    for (int r = start_rank; r <= end_rank; ++r)
    {
        for (int f = 0; f < 8; ++f)
        {
            int sq = (r << 3) | f;
            if (outpost_eligible[side][sq] && (enemy_pawns & outpost_mask[side][sq]) == 0)
            {
                outposts |= (1ULL << sq);
            }
        }
    }
    return outposts;
}

static inline bool is_outpost_square(const Board *board, int square, int side)
{
    if (!outpost_eligible[side][square])
    {
        return false;
    }

    U64 enemy_pawns = (side == WHITE) ? board->pieces[BLACK_PAWN] : board->pieces[WHITE_PAWN];
    return (enemy_pawns & outpost_mask[side][square]) == 0;
}

static inline void compute_side_attacks(const Board *board, int side, U64 pawn_attacks, U64 occupancy, U64 *out_all_attacks, U64 *out_non_king_attacks)
{
    U64 non_king = pawn_attacks;
    U64 knights = board->pieces[side == WHITE ? WHITE_KNIGHT : BLACK_KNIGHT];
    while (knights)
        non_king |= bitboard_knight_attacks(bitboard_pop_lsb(&knights));

    U64 bishops = board->pieces[side == WHITE ? WHITE_BISHOP : BLACK_BISHOP] | board->pieces[side == WHITE ? WHITE_QUEEN : BLACK_QUEEN];
    while (bishops)
        non_king |= bitboard_bishop_attacks(bitboard_pop_lsb(&bishops), occupancy);

    U64 rooks = board->pieces[side == WHITE ? WHITE_ROOK : BLACK_ROOK] | board->pieces[side == WHITE ? WHITE_QUEEN : BLACK_QUEEN];
    while (rooks)
        non_king |= bitboard_rook_attacks(bitboard_pop_lsb(&rooks), occupancy);

    *out_non_king_attacks = non_king;
    int ksq = board->king_square[side];
    *out_all_attacks = non_king | (ksq >= 0 ? bitboard_king_attacks(ksq) : 0ULL);
}

static inline void apply_check_bonus(Score *s,
                                     EvalTrace *trace,
                                     int pt_idx,
                                     U64 attacks,
                                     U64 check_target_sqs,
                                     U64 own_occ,
                                     U64 safe_squares,
                                     int side,
                                     int board_side,
                                     bool is_white)
{
    // Fast exit for pieces with no checks
    U64 checks = attacks & check_target_sqs & ~own_occ;
    if (checks)
    {
        int stm_idx = (board_side == side) ? 1 : 0; // STM vs NSTM get different bonus
        bool is_safe = (checks & safe_squares) != 0;
        int safe_idx = is_safe ? 1 : 0; // Safe vs unsafe checks get different bonus
        int check_idx = pt_idx * 4 + stm_idx * 2 + safe_idx;

        s->mg += check_bonus_mg[check_idx];
        s->eg += check_bonus_eg[check_idx];

        if (__builtin_expect(trace != NULL, 0))
        {
            trace->check_bonus_counts[check_idx] += (int8_t)(is_white ? 1 : -1);
        }
    }
}

// Evaluates MG and EG logic distinctly, without passing phase weight
static Score evaluate_piece(const Board *board,
                            int piece,
                            int square,
                            U64 passed_pawns,
                            U64 own_pawns,
                            const int white_pawns_per_file[8],
                            const int black_pawns_per_file[8],
                            U64 all_pieces,
                            U64 all_pawns,
                            U64 white_central_blocked_mask,
                            U64 black_central_blocked_mask,
                            int knight_open_position_penalty_mg,
                            int knight_open_position_penalty_eg,
                            U64 enemy_king_ring,
                            int *king_ring_attackers_mg,
                            int *king_ring_attackers_eg,
                            U64 own_king_ring,
                            int *king_ring_defenders_mg,
                            int *king_ring_defenders_eg,
                            bool is_hanging,
                            U64 outposts,
                            U64 enemy_pawn_attacks,
                            U64 check_target_sqs,
                            U64 safe_squares,
                            EvalTrace *trace)
{
    (void)knight_open_position_penalty_mg;
    (void)knight_open_position_penalty_eg;
    int side = board_piece_color(piece);
    int type = board_piece_type(piece);
    int file = file_of(square);
    int rank = rank_of(square);
    bool is_white = (side == WHITE);

    // Base material applies MG and EG values
    Score s = make_score(piece_values_mg[type], piece_values_eg[type]);

    int16_t *trace_attackers = NULL;
    int16_t *trace_defenders = NULL;
    if (__builtin_expect(trace != NULL, 0))
    {
        trace_attackers = is_white ? &trace->black_attackers[0] : &trace->white_attackers[0];
        trace_defenders = is_white ? &trace->white_defenders[0] : &trace->black_defenders[0];
    }

    switch (type)
    {
    case WHITE_PAWN:
    {
        int pawn_rank = is_white ? rank : (7 - rank);
        if (passed_pawns & (1ULL << square))
        {
            // Passed pawns get a rank based bonus
            s.mg += passed_pawn_rank_bonus_mg[pawn_rank - 1];
            s.eg += passed_pawn_rank_bonus_eg[pawn_rank - 1];
            if (__builtin_expect(trace != NULL, 0))
            {
                trace->passed_pawn_counts[pawn_rank - 1] += is_white ? 1 : -1;
            }
        }

        // Phalanx pawns get a rank based bonus
        U64 connected_mask = 0;
        if (file > 0)
        {
            connected_mask |= (1ULL << (square - 1));
            if (rank > 0)
                connected_mask |= (1ULL << (square - 9));
            if (rank < 7)
                connected_mask |= (1ULL << (square + 7));
        }
        if (file < 7)
        {
            connected_mask |= (1ULL << (square + 1));
            if (rank > 0)
                connected_mask |= (1ULL << (square - 7));
            if (rank < 7)
                connected_mask |= (1ULL << (square + 9));
        }

        if (own_pawns & connected_mask)
        {
            s.mg += phalanx_pawn_rank_bonus_mg[pawn_rank - 1];
            s.eg += phalanx_pawn_rank_bonus_eg[pawn_rank - 1];
            if (__builtin_expect(trace != NULL, 0))
            {
                trace->phalanx_pawn_counts[pawn_rank - 1] += is_white ? 1 : -1;
            }
        }

        const int *pawns_per_file = is_white ? white_pawns_per_file : black_pawns_per_file;
        int this_file_count = pawns_per_file[file];

        if (this_file_count > 1)
        {
            // Doubled pawn penalty
            score_param(&s, trace, DOUBLED_PAWN_PENALTY, -(this_file_count - 1), is_white);
        }

        bool has_left = (file > 0) && (pawns_per_file[file - 1] > 0);
        bool has_right = (file < 7) && (pawns_per_file[file + 1] > 0);
        if (!has_left && !has_right)
        {
            // Isolated pawn penalty
            score_param(&s, trace, ISOLATED_PAWN_PENALTY, -1, is_white);
        }
        else if (file > 0 && file < 7)
        {
            // Backwards pawn penalty: pawns whose adjacent friendly pawns are strictly more advanced
            U64 ahead_mask = bitboard_passed_pawn_mask(side, square);
            U64 ahead_left = ahead_mask & file_masks[file - 1];
            U64 ahead_right = ahead_mask & file_masks[file + 1];
            U64 same_or_lower_left = file_masks[file - 1] & ~ahead_left;
            U64 same_or_lower_right = file_masks[file + 1] & ~ahead_right;

            bool has_ahead_left = (own_pawns & ahead_left) != 0;
            bool has_ahead_right = (own_pawns & ahead_right) != 0;
            bool has_same_or_lower_left = (own_pawns & same_or_lower_left) != 0;
            bool has_same_or_lower_right = (own_pawns & same_or_lower_right) != 0;

            if (has_ahead_left && has_ahead_right && !has_same_or_lower_left && !has_same_or_lower_right)
            {
                score_param(&s, trace, BACKWARD_PAWN_PENALTY, -1, is_white);
            }
        }
        break;
    }
    case WHITE_KNIGHT:
    {
        // Knights reduce in value as pawns leave the board
        int pawns_lost = 16 - __builtin_popcountll(all_pawns);
        score_param(&s, trace, KNIGHT_PAWN_COUNT_PENALTY, -pawns_lost, is_white);

        // Score knights based on mobility
        U64 attacks = bitboard_knight_attacks(square);
        int mobility = __builtin_popcountll(attacks);
        score_param(&s, trace, KNIGHT_MOBILITY_BONUS, mobility, is_white);

        // Penalty for moves to squares attacked by enemy pawns or occupied by friendly pieces
        U64 bad_targets = attacks & (enemy_pawn_attacks | board->occupancy[side]);
        int bad_moves = __builtin_popcountll(bad_targets);
        score_param(&s, trace, KNIGHT_BAD_MOVE_PENALTY, -bad_moves, is_white);

        U64 blocked_mask = is_white ? white_central_blocked_mask : black_central_blocked_mask;
        if (blocked_mask & (1ULL << square))
        {
            score_param(&s, trace, PAWN_BLOCKING_PENALTY, -1, is_white);
        }

        if (outposts & (1ULL << square))
        {
            score_param(&s, trace, KNIGHT_OUTPOST_BONUS, 1, is_white);
        }

        U64 legal_moves = attacks & ~board->occupancy[side];
        int outpost_moves = __builtin_popcountll(legal_moves & outposts);
        score_param(&s, trace, OUTPOST_MOVE_BONUS, outpost_moves, is_white);

        int attacks_count = __builtin_popcountll(attacks & enemy_king_ring);
        record_king_ring_attacks(type, attacks_count, king_ring_attackers_mg, king_ring_attackers_eg, trace_attackers);

        int defenses_count = __builtin_popcountll(attacks & own_king_ring);
        record_king_ring_defenses(type, defenses_count, is_hanging, king_ring_defenders_mg, king_ring_defenders_eg, trace_defenders);

        apply_check_bonus(&s, trace, 0, attacks, check_target_sqs, board->occupancy[side], safe_squares, side, board->side, is_white);
        break;
    }
    case WHITE_BISHOP:
    {
        U64 attacks = bitboard_bishop_attacks(square, all_pieces);
        int control = __builtin_popcountll(attacks);
        score_param(&s, trace, BISHOP_CONTROL_BONUS, control, is_white);

        U64 attacks_pawns = bitboard_bishop_attacks(square, all_pawns);
        U64 xray_attacks_mask = attacks_pawns & ~attacks;
        int xray_control = __builtin_popcountll(xray_attacks_mask);
        score_param(&s, trace, BISHOP_XRAY_CONTROL_BONUS, xray_control, is_white);

        // Deduct penalty for each friendly pawn on its square colour
        U64 color_mask = ((1ULL << square) & DARK_SQUARES) ? DARK_SQUARES : ~DARK_SQUARES;
        int pawns_on_color = __builtin_popcountll(own_pawns & color_mask);
        score_param(&s, trace, BAD_BISHOP_PENALTY, -pawns_on_color, is_white);

        U64 blocked_mask = is_white ? white_central_blocked_mask : black_central_blocked_mask;
        if (blocked_mask & (1ULL << square))
        {
            score_param(&s, trace, PAWN_BLOCKING_PENALTY, -1, is_white);
        }

        if (outposts & (1ULL << square))
        {
            score_param(&s, trace, BISHOP_OUTPOST_BONUS, 1, is_white);
        }

        // Batteries
        U64 own_bishops_queens = board->pieces[side == WHITE ? WHITE_BISHOP : BLACK_BISHOP] | board->pieces[side == WHITE ? WHITE_QUEEN : BLACK_QUEEN];
        // Pins
        U64 enemy_bishops_queens = board->pieces[side == WHITE ? BLACK_BISHOP : WHITE_BISHOP] | board->pieces[side == WHITE ? BLACK_QUEEN : WHITE_QUEEN];
        // All X-ray attacks
        U64 frontline_diagonals = attacks & (own_bishops_queens | enemy_bishops_queens);

        // Attacks without x-rayed pieces
        U64 xray_occupancy = all_pieces ^ frontline_diagonals;
        U64 xray_attacks = bitboard_bishop_attacks(square, xray_occupancy);
        int xray_count = __builtin_popcountll(xray_attacks & enemy_king_ring);
        record_king_ring_attacks(type, xray_count, king_ring_attackers_mg, king_ring_attackers_eg, trace_attackers);
        int xray_def = __builtin_popcountll(xray_attacks & own_king_ring);
        record_king_ring_defenses(type, xray_def, is_hanging, king_ring_defenders_mg, king_ring_defenders_eg, trace_defenders);

        apply_check_bonus(&s, trace, 1, attacks, check_target_sqs, board->occupancy[side], safe_squares, side, board->side, is_white);
        break;
    }
    case WHITE_ROOK:
    {
        U64 attacks = bitboard_rook_attacks(square, all_pieces);
        int control = __builtin_popcountll(attacks);
        score_param(&s, trace, ROOK_CONTROL_BONUS, control, is_white);

        U64 attacks_pawns = bitboard_rook_attacks(square, all_pawns);
        U64 xray_attacks_mask = attacks_pawns & ~attacks;
        int xray_control = __builtin_popcountll(xray_attacks_mask);
        score_param(&s, trace, ROOK_XRAY_CONTROL_BONUS, xray_control, is_white);

        U64 file_mask = file_masks[file];
        if ((all_pawns & file_mask) == 0) // Open file bonus: + points if no pawns on the file
        {
            score_param(&s, trace, ROOK_OPEN_FILE_BONUS, 1, is_white);
        }
        else if ((own_pawns & file_mask) == 0) // Half-open file, no friendly pawns on the file
        {
            score_param(&s, trace, ROOK_HALF_OPEN_FILE_BONUS, 1, is_white);
        }

        // Batteries
        U64 own_rooks_queens = board->pieces[side == WHITE ? WHITE_ROOK : BLACK_ROOK] | board->pieces[side == WHITE ? WHITE_QUEEN : BLACK_QUEEN];
        // Pins
        U64 enemy_rooks_queens = board->pieces[side == WHITE ? BLACK_ROOK : WHITE_ROOK] | board->pieces[side == WHITE ? BLACK_QUEEN : WHITE_QUEEN];
        // All X-ray attacks
        U64 frontline_orthogonals = attacks & (own_rooks_queens | enemy_rooks_queens);

        // Attacks without x-rayed pieces
        U64 xray_occupancy = all_pieces ^ frontline_orthogonals;
        U64 xray_attacks = bitboard_rook_attacks(square, xray_occupancy);
        int xray_count = __builtin_popcountll(xray_attacks & enemy_king_ring);
        record_king_ring_attacks(type, xray_count, king_ring_attackers_mg, king_ring_attackers_eg, trace_attackers);
        int xray_def = __builtin_popcountll(xray_attacks & own_king_ring);
        record_king_ring_defenses(type, xray_def, is_hanging, king_ring_defenders_mg, king_ring_defenders_eg, trace_defenders);

        apply_check_bonus(&s, trace, 2, attacks, check_target_sqs, board->occupancy[side], safe_squares, side, board->side, is_white);
        break;
    }
    case WHITE_QUEEN:
    {
        U64 bishop_atk = bitboard_bishop_attacks(square, all_pieces);
        U64 rook_atk = bitboard_rook_attacks(square, all_pieces);
        U64 attacks = bishop_atk | rook_atk;

        int control = __builtin_popcountll(attacks);
        score_param(&s, trace, QUEEN_CONTROL_BONUS, control, is_white);

        U64 attacks_pawns = bitboard_queen_attacks(square, all_pawns);
        U64 xray_attacks_mask = attacks_pawns & ~attacks;
        int xray_control = __builtin_popcountll(xray_attacks_mask);
        score_param(&s, trace, QUEEN_XRAY_CONTROL_BONUS, xray_control, is_white);

        // Queen tropism: reward the queen for being close to the enemy king
        int enemy_king_sq = board->king_square[side ^ 1];
        if (enemy_king_sq >= 0)
        {
            int dist = manhattan_distance[square][enemy_king_sq];
            score_param(&s, trace, QUEEN_TROPISM_BONUS, 16 - dist, is_white);
        }

        // Diagonal direct & X-ray attacks
        U64 own_bishops_queens = board->pieces[side == WHITE ? WHITE_BISHOP : BLACK_BISHOP] | board->pieces[side == WHITE ? WHITE_QUEEN : BLACK_QUEEN];
        U64 enemy_bishops_queens = board->pieces[side == WHITE ? BLACK_BISHOP : WHITE_BISHOP] | board->pieces[side == WHITE ? BLACK_QUEEN : WHITE_QUEEN];
        U64 frontline_diagonals = bishop_atk & (own_bishops_queens | enemy_bishops_queens);

        // Attacks without x-rayed pieces
        U64 xray_occupancy = all_pieces ^ frontline_diagonals;
        U64 xray_bishop_attacks = bitboard_bishop_attacks(square, xray_occupancy);
        int bishop_xray = __builtin_popcountll(xray_bishop_attacks & enemy_king_ring);
        record_king_ring_attacks(type, bishop_xray, king_ring_attackers_mg, king_ring_attackers_eg, trace_attackers);
        int bishop_xray_def = __builtin_popcountll(xray_bishop_attacks & own_king_ring);
        record_king_ring_defenses(type, bishop_xray_def, is_hanging, king_ring_defenders_mg, king_ring_defenders_eg, trace_defenders);

        // Orthogonal direct & X-ray attacks
        U64 own_rooks_queens = board->pieces[side == WHITE ? WHITE_ROOK : BLACK_ROOK] | board->pieces[side == WHITE ? WHITE_QUEEN : BLACK_QUEEN];
        U64 enemy_rooks_queens = board->pieces[side == WHITE ? BLACK_ROOK : WHITE_ROOK] | board->pieces[side == WHITE ? BLACK_QUEEN : WHITE_QUEEN];
        U64 frontline_orthogonals = rook_atk & (own_rooks_queens | enemy_rooks_queens);

        // Attacks without x-rayed pieces
        xray_occupancy = all_pieces ^ frontline_orthogonals;
        U64 xray_rook_attacks = bitboard_rook_attacks(square, xray_occupancy);
        int rook_xray = __builtin_popcountll(xray_rook_attacks & enemy_king_ring);
        record_king_ring_attacks(type, rook_xray, king_ring_attackers_mg, king_ring_attackers_eg, trace_attackers);
        int rook_xray_def = __builtin_popcountll(xray_rook_attacks & own_king_ring);
        record_king_ring_defenses(type, rook_xray_def, is_hanging, king_ring_defenders_mg, king_ring_defenders_eg, trace_defenders);

        apply_check_bonus(&s, trace, 3, attacks, check_target_sqs, board->occupancy[side], safe_squares, side, board->side, is_white);
        break;
    }
    case WHITE_KING:
    {
        // Test Queen rays to determine how open king is
        int attacks_all = __builtin_popcountll(bitboard_queen_attacks(square, all_pieces));
        // Test Queen rays through pawns as a proxy for pawn shield (ignoring back rank)
        int attacks_pawns = __builtin_popcountll(bitboard_queen_attacks(square, all_pawns));

        score_param(&s, trace, KING_EXPOSURE_PENALTY, -attacks_all, is_white);
        score_param(&s, trace, PAWN_SHIELD_PENALTY, -attacks_pawns, is_white);

        // Calculate shortest King corner distance
        int corner_distance = manhattan_distance[square][0];
        if (manhattan_distance[square][7] < corner_distance)
            corner_distance = manhattan_distance[square][7];
        if (manhattan_distance[square][56] < corner_distance)
            corner_distance = manhattan_distance[square][56];
        if (manhattan_distance[square][63] < corner_distance)
            corner_distance = manhattan_distance[square][63];

        score_param_diff(&s, trace, KING_CORNER_DISTANCE_BONUS, -corner_distance, +corner_distance, is_white);
        break;
    }
    default:
        break;
    }
    return s;
}

static Score evaluate_pawn_structure(const Board *board,
                                     U64 white_pawns,
                                     U64 black_pawns,
                                     U64 white_passed_pawns,
                                     U64 black_passed_pawns,
                                     const int white_pawns_per_file[8],
                                     const int black_pawns_per_file[8],
                                     EvalTrace *trace)
{
    Score s = make_score(0, 0);

    // Evaluate White Pawns
    U64 wp = white_pawns;
    while (wp)
    {
        int square = bitboard_pop_lsb(&wp);
        Score val = evaluate_piece(board, WHITE_PAWN, square, white_passed_pawns, white_pawns, white_pawns_per_file, black_pawns_per_file, 0, 0, 0, 0, 0, 0, 0, NULL, NULL, 0, NULL, NULL, false, 0ULL, 0ULL, 0ULL, 0ULL, trace);
        s.mg += val.mg;
        s.eg += val.eg;
    }

    // Evaluate Black Pawns
    U64 bp = black_pawns;
    while (bp)
    {
        int square = bitboard_pop_lsb(&bp);
        Score val = evaluate_piece(board, BLACK_PAWN, square, black_passed_pawns, black_pawns, white_pawns_per_file, black_pawns_per_file, 0, 0, 0, 0, 0, 0, 0, NULL, NULL, 0, NULL, NULL, false, 0ULL, 0ULL, 0ULL, 0ULL, trace);
        s.mg -= val.mg;
        s.eg -= val.eg;
    }

    return s;
}

// A hanging piece (according to this function) is a piece attacked by a lower value enemy piece
static void calculate_hanging_piece_penalties(const Board *board,
                                              int *white_penalty,
                                              int *black_penalty,
                                              U64 *white_hanging_mask,
                                              U64 *black_hanging_mask)
{
    *white_penalty = 0;
    *black_penalty = 0;
    *white_hanging_mask = 0ULL;
    *black_hanging_mask = 0ULL;

    U64 wp = board->pieces[WHITE_PAWN];
    U64 wn = board->pieces[WHITE_KNIGHT];
    U64 wb = board->pieces[WHITE_BISHOP];
    U64 wr = board->pieces[WHITE_ROOK];
    U64 wq = board->pieces[WHITE_QUEEN];

    U64 bp = board->pieces[BLACK_PAWN];
    U64 bn = board->pieces[BLACK_KNIGHT];
    U64 bb = board->pieces[BLACK_BISHOP];
    U64 br = board->pieces[BLACK_ROOK];
    U64 bq = board->pieces[BLACK_QUEEN];

    U64 occupancy = board->occupancy[BOTH];

    // Calculate white's hanging pieces
    U64 white_targets = wn | wb | wr | wq;
    U64 black_attackers = bp | bn | bb | br;

    if (white_targets && black_attackers)
    {
        int penalty = 0;
        if (bp)
        {
            U64 temp = wn;
            while (temp)
            {
                int sq = bitboard_pop_lsb(&temp);
                U64 pawns = bitboard_pawn_attacks(WHITE, sq) & bp;
                if (pawns)
                {
                    *white_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(pawns) * 2;
                }
            }
            temp = wb;
            while (temp)
            {
                int sq = bitboard_pop_lsb(&temp);
                U64 pawns = bitboard_pawn_attacks(WHITE, sq) & bp;
                if (pawns)
                {
                    *white_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(pawns) * 2;
                }
            }
        }
        if (bp || bn || bb)
        {
            U64 temp = wr;
            while (temp)
            {
                int sq = bitboard_pop_lsb(&temp);
                if (bp)
                {
                    U64 pawns = bitboard_pawn_attacks(WHITE, sq) & bp;
                    if (pawns)
                    {
                        *white_hanging_mask |= (1ULL << sq);
                        penalty += __builtin_popcountll(pawns) * 4;
                    }
                }
                U64 kb = 0;
                if (bn)
                    kb |= bitboard_knight_attacks(sq) & bn;
                if (bb)
                    kb |= bitboard_bishop_attacks(sq, occupancy) & bb;
                if (kb)
                {
                    *white_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(kb) * 2;
                }
            }
        }
        U64 temp = wq;
        while (temp)
        {
            int sq = bitboard_pop_lsb(&temp);
            if (bp)
            {
                U64 pawns = bitboard_pawn_attacks(WHITE, sq) & bp;
                if (pawns)
                {
                    *white_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(pawns) * 8;
                }
            }
            U64 kb = 0;
            if (bn)
                kb |= bitboard_knight_attacks(sq) & bn;
            if (bb)
                kb |= bitboard_bishop_attacks(sq, occupancy) & bb;
            if (kb)
            {
                *white_hanging_mask |= (1ULL << sq);
                penalty += __builtin_popcountll(kb) * 6;
            }
            if (br)
            {
                U64 rooks = bitboard_rook_attacks(sq, occupancy) & br;
                if (rooks)
                {
                    *white_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(rooks) * 4;
                }
            }
        }
        *white_penalty = penalty;
    }

    // Calculate black's hanging pieces
    U64 black_targets = bn | bb | br | bq;
    U64 white_attackers = wp | wn | wb | wr;

    if (black_targets && white_attackers)
    {
        int penalty = 0;
        if (wp)
        {
            U64 temp = bn;
            while (temp)
            {
                int sq = bitboard_pop_lsb(&temp);
                U64 pawns = bitboard_pawn_attacks(BLACK, sq) & wp;
                if (pawns)
                {
                    *black_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(pawns) * 2;
                }
            }
            temp = bb;
            while (temp)
            {
                int sq = bitboard_pop_lsb(&temp);
                U64 pawns = bitboard_pawn_attacks(BLACK, sq) & wp;
                if (pawns)
                {
                    *black_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(pawns) * 2;
                }
            }
        }
        if (wp || wn || wb)
        {
            U64 temp = br;
            while (temp)
            {
                int sq = bitboard_pop_lsb(&temp);
                if (wp)
                {
                    U64 pawns = bitboard_pawn_attacks(BLACK, sq) & wp;
                    if (pawns)
                    {
                        *black_hanging_mask |= (1ULL << sq);
                        penalty += __builtin_popcountll(pawns) * 4;
                    }
                }
                U64 kb = 0;
                if (wn)
                    kb |= bitboard_knight_attacks(sq) & wn;
                if (wb)
                    kb |= bitboard_bishop_attacks(sq, occupancy) & wb;
                if (kb)
                {
                    *black_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(kb) * 2;
                }
            }
        }
        U64 temp = bq;
        while (temp)
        {
            int sq = bitboard_pop_lsb(&temp);
            if (wp)
            {
                U64 pawns = bitboard_pawn_attacks(BLACK, sq) & wp;
                if (pawns)
                {
                    *black_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(pawns) * 8;
                }
            }
            U64 kb = 0;
            if (wn)
                kb |= bitboard_knight_attacks(sq) & wn;
            if (wb)
                kb |= bitboard_bishop_attacks(sq, occupancy) & wb;
            if (kb)
            {
                *black_hanging_mask |= (1ULL << sq);
                penalty += __builtin_popcountll(kb) * 6;
            }
            if (wr)
            {
                U64 rooks = bitboard_rook_attacks(sq, occupancy) & wr;
                if (rooks)
                {
                    *black_hanging_mask |= (1ULL << sq);
                    penalty += __builtin_popcountll(rooks) * 4;
                }
            }
        }
        *black_penalty = penalty;
    }
}

// Reward every square that is behind a friendly pawn, not attacked by an enemy pawn, C/D/E/F files, 2/3/4 respective rank
static int evaluate_space_advantage(const Board *board, int side, U64 enemy_pawn_attacks)
{
    U64 own_pawns = board->pieces[side == WHITE ? WHITE_PAWN : BLACK_PAWN];
    int safe_squares_count = 0;

    for (int f = 2; f <= 5; ++f) // C/D/E/F files
    {
        U64 pawns_on_file = own_pawns & file_masks[f];
        if (!pawns_on_file)
            continue;

        if (side == WHITE)
        {
            int max_rank = -1;
            U64 tmp = pawns_on_file;
            while (tmp)
            {
                int sq = bitboard_pop_lsb(&tmp);
                int r = sq / 8;
                if (r > max_rank)
                    max_rank = r;
            } // Find most advanced pawn on file

            for (int r = 1; r <= 3; ++r) // 2/3/4 ranks
            {
                if (r < max_rank) // Behind pawn
                {
                    int sq = r * 8 + f;
                    if (((1ULL << sq) & enemy_pawn_attacks) == 0) // Not attacked by enemy pawn
                    {
                        safe_squares_count++;
                    }
                }
            }
        }
        else
        {
            int min_rank = 8;
            U64 tmp = pawns_on_file;
            while (tmp)
            {
                int sq = bitboard_pop_lsb(&tmp);
                int r = sq / 8;
                if (r < min_rank)
                    min_rank = r;
            }

            for (int r = 6; r >= 4; --r)
            {
                if (r > min_rank)
                {
                    int sq = r * 8 + f;
                    if (((1ULL << sq) & enemy_pawn_attacks) == 0)
                    {
                        safe_squares_count++;
                    }
                }
            }
        }
    }

    return safe_squares_count; // Will be multiplied by SPACE_BONUS
}

// Eval entrypoint, position to static score (perspective side to move)
static int evaluate_internal(Board *board, EvalTrace *trace)
{
    if (!eval_initialised)
    {
        init_eval();
    }

    if (board == NULL)
        return 0;

    if (trace != NULL)
    {
        trace->side_to_move = (board->side == WHITE) ? 1 : -1;
        trace->custom_eg_scale = 256;
        trace->is_ocb = (int8_t)is_ocb(board);

        trace->total_pieces[0] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_KNIGHT]) + __builtin_popcountll(board->pieces[BLACK_KNIGHT]));
        trace->total_pieces[1] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_BISHOP]) + __builtin_popcountll(board->pieces[BLACK_BISHOP]));
        trace->total_pieces[2] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_ROOK]) + __builtin_popcountll(board->pieces[BLACK_ROOK]));
        trace->total_pieces[3] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_QUEEN]) + __builtin_popcountll(board->pieces[BLACK_QUEEN]));

        trace->piece_counts[0] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_PAWN]) - __builtin_popcountll(board->pieces[BLACK_PAWN]));
        trace->piece_counts[1] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_KNIGHT]) - __builtin_popcountll(board->pieces[BLACK_KNIGHT]));
        trace->piece_counts[2] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_BISHOP]) - __builtin_popcountll(board->pieces[BLACK_BISHOP]));
        trace->piece_counts[3] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_ROOK]) - __builtin_popcountll(board->pieces[BLACK_ROOK]));
        trace->piece_counts[4] = (int8_t)(__builtin_popcountll(board->pieces[WHITE_QUEEN]) - __builtin_popcountll(board->pieces[BLACK_QUEEN]));
    }

    int phase = get_endgame_weight(board); // 0 (MG) to 1024 (EG)

    const EndgameEntry *eg_entry = NULL;
    if (phase >= 512 || trace != NULL)
    {
        eg_entry = endgame_probe(board);
        if (eg_entry != NULL)
        {
            if (eg_entry->eval_fn != NULL)
            {
                if (trace != NULL)
                {
                    trace->is_special_eval = 1;
                    trace->special_eval_score = eg_entry->eval_fn(board, eg_entry->strong_side);
                }
                else
                {
                    return eg_entry->eval_fn(board, eg_entry->strong_side);
                }
            }
            if (eg_entry->scale_fn != NULL && trace != NULL)
            {
                trace->custom_eg_scale = (int16_t)eg_entry->scale_fn(board, eg_entry->strong_side);
            }
        }
    }

    Score white_score = make_score(0, 0);
    Score black_score = make_score(0, 0);

    U64 white_pawns = board->pieces[WHITE_PAWN];
    U64 black_pawns = board->pieces[BLACK_PAWN];
    U64 all_pawns = white_pawns | black_pawns;

    U64 white_pawn_attacks = pawn_attacks_white(white_pawns);
    U64 black_pawn_attacks = pawn_attacks_black(black_pawns);

    U64 white_central_blocked_mask = (white_pawns & king_sq_central_files[board->king_square[WHITE]]) << 8;
    U64 black_central_blocked_mask = (black_pawns & king_sq_central_files[board->king_square[BLACK]]) >> 8;

    U64 all_pieces = board->occupancy[BOTH];

    int pawns_lost = 16 - __builtin_popcountll(all_pawns);
    int knight_open_position_penalty_mg = eval_parameters_mg[KNIGHT_PAWN_COUNT_PENALTY] * pawns_lost;
    int knight_open_position_penalty_eg = eval_parameters_eg[KNIGHT_PAWN_COUNT_PENALTY] * pawns_lost;

    // Probe pawn structure cache
    U64 pawn_key = board_pawn_key(board);
    int pawn_idx = (int)(pawn_key & (PAWN_TABLE_SIZE - 1));
    Score pawn_score;
    U64 white_passed_pawns;
    U64 black_passed_pawns;
    U64 white_outposts;
    U64 black_outposts;

    if (trace == NULL && pawn_table[pawn_idx].key == pawn_key && pawn_table[pawn_idx].eval_version == current_eval_version)
    {
        pawn_score.mg = pawn_table[pawn_idx].mg;
        pawn_score.eg = pawn_table[pawn_idx].eg;
        white_passed_pawns = pawn_table[pawn_idx].white_passed_pawns;
        black_passed_pawns = pawn_table[pawn_idx].black_passed_pawns;
        white_outposts = pawn_table[pawn_idx].white_outposts;
        black_outposts = pawn_table[pawn_idx].black_outposts;
    }
    else
    {
        white_passed_pawns = mark_passed_pawns(board, WHITE);
        black_passed_pawns = mark_passed_pawns(board, BLACK);

        white_outposts = compute_outposts(black_pawns, WHITE);
        black_outposts = compute_outposts(white_pawns, BLACK);

        int white_pawns_per_file[8];
        int black_pawns_per_file[8];
        count_pawns_per_file(white_pawns, white_pawns_per_file);
        count_pawns_per_file(black_pawns, black_pawns_per_file);

        pawn_score = evaluate_pawn_structure(board, white_pawns, black_pawns, white_passed_pawns, black_passed_pawns, white_pawns_per_file, black_pawns_per_file, trace);

        if (trace == NULL)
        {
            pawn_table[pawn_idx].key = pawn_key;
            pawn_table[pawn_idx].mg = pawn_score.mg;
            pawn_table[pawn_idx].eg = pawn_score.eg;
            pawn_table[pawn_idx].white_passed_pawns = white_passed_pawns;
            pawn_table[pawn_idx].black_passed_pawns = black_passed_pawns;
            pawn_table[pawn_idx].white_outposts = white_outposts;
            pawn_table[pawn_idx].black_outposts = black_outposts;
            pawn_table[pawn_idx].eval_version = current_eval_version;
        }
    }

    // Space advantage bonus
    int white_space = evaluate_space_advantage(board, WHITE, black_pawn_attacks);
    int black_space = evaluate_space_advantage(board, BLACK, white_pawn_attacks);

    score_param(&white_score, trace, SPACE_BONUS, white_space, true);
    score_param(&black_score, trace, SPACE_BONUS, black_space, false);

    // Passed pawn king proximity adjustments
    int white_king_sq = board->king_square[WHITE];
    int black_king_sq = board->king_square[BLACK];

    U64 w_pass = white_passed_pawns;
    while (w_pass)
    {
        int square = bitboard_pop_lsb(&w_pass);
        int friendly_dist = manhattan_distance[square][white_king_sq];
        int enemy_dist = manhattan_distance[square][black_king_sq];

        score_param(&white_score, trace, PASSED_PAWN_FRIENDLY_KING_PROXIMITY, -friendly_dist, true);
        score_param(&white_score, trace, PASSED_PAWN_ENEMY_KING_PROXIMITY, enemy_dist, true);
    }

    U64 b_pass = black_passed_pawns;
    while (b_pass)
    {
        int square = bitboard_pop_lsb(&b_pass);
        int friendly_dist = manhattan_distance[square][black_king_sq];
        int enemy_dist = manhattan_distance[square][white_king_sq];

        score_param(&black_score, trace, PASSED_PAWN_FRIENDLY_KING_PROXIMITY, -friendly_dist, false);
        score_param(&black_score, trace, PASSED_PAWN_ENEMY_KING_PROXIMITY, enemy_dist, false);
    }

    U64 white_king_ring = bitboard_king_attacks(board->king_square[WHITE]);
    U64 black_king_ring = bitboard_king_attacks(board->king_square[BLACK]);

    int black_pawn_attacks_count = __builtin_popcountll(black_pawn_attacks & white_king_ring);
    int white_pawn_attacks_count = __builtin_popcountll(white_pawn_attacks & black_king_ring);
    int white_pawn_defenses_count = __builtin_popcountll(white_pawn_attacks & white_king_ring);
    int black_pawn_defenses_count = __builtin_popcountll(black_pawn_attacks & black_king_ring);

    if (trace != NULL)
    {
        trace->white_attackers[0] = (int16_t)black_pawn_attacks_count;
        trace->black_attackers[0] = (int16_t)white_pawn_attacks_count;
        trace->white_defenders[0] = (int16_t)white_pawn_defenses_count;
        trace->black_defenders[0] = (int16_t)black_pawn_defenses_count;
    }

    int white_king_ring_attackers_mg =
        piece_attack_weights_mg[0] * black_pawn_attacks_count;

    int white_king_ring_attackers_eg =
        piece_attack_weights_eg[0] * black_pawn_attacks_count;

    int black_king_ring_attackers_mg =
        piece_attack_weights_mg[0] * white_pawn_attacks_count;

    int black_king_ring_attackers_eg =
        piece_attack_weights_eg[0] * white_pawn_attacks_count;

    int white_king_ring_defenders_mg =
        piece_defense_weights_mg[0] * white_pawn_defenses_count;

    int white_king_ring_defenders_eg =
        piece_defense_weights_eg[0] * white_pawn_defenses_count;

    int black_king_ring_defenders_mg =
        piece_defense_weights_mg[0] * black_pawn_defenses_count;

    int black_king_ring_defenders_eg =
        piece_defense_weights_eg[0] * black_pawn_defenses_count;

    int white_hanging_penalty_sum = 0;
    int black_hanging_penalty_sum = 0;
    U64 white_hanging_mask = 0ULL;
    U64 black_hanging_mask = 0ULL;
    calculate_hanging_piece_penalties(board, &white_hanging_penalty_sum, &black_hanging_penalty_sum, &white_hanging_mask, &black_hanging_mask);

    U64 white_all_attacks, white_non_king_attacks;
    U64 black_all_attacks, black_non_king_attacks;
    compute_side_attacks(board, WHITE, white_pawn_attacks, all_pieces, &white_all_attacks, &white_non_king_attacks);
    compute_side_attacks(board, BLACK, black_pawn_attacks, all_pieces, &black_all_attacks, &black_non_king_attacks);

    // Safe square cannot contain friendly piece, cannot be attacked by enemy non-king and if attacked by enemy king, then must be defended by friendly piece
    U64 white_safe_squares = ~board->occupancy[WHITE] & ~black_non_king_attacks & (~black_all_attacks | white_all_attacks);
    U64 black_safe_squares = ~board->occupancy[BLACK] & ~white_non_king_attacks & (~white_all_attacks | black_all_attacks);

    // Generate attacks from king square to determine possible checks
    U64 w_knight_checks = (black_king_sq >= 0) ? bitboard_knight_attacks(black_king_sq) : 0ULL;
    U64 w_bishop_checks = (black_king_sq >= 0) ? bitboard_bishop_attacks(black_king_sq, all_pieces) : 0ULL;
    U64 w_rook_checks = (black_king_sq >= 0) ? bitboard_rook_attacks(black_king_sq, all_pieces) : 0ULL;
    U64 w_queen_checks = w_bishop_checks | w_rook_checks;

    U64 b_knight_checks = (white_king_sq >= 0) ? bitboard_knight_attacks(white_king_sq) : 0ULL;
    U64 b_bishop_checks = (white_king_sq >= 0) ? bitboard_bishop_attacks(white_king_sq, all_pieces) : 0ULL;
    U64 b_rook_checks = (white_king_sq >= 0) ? bitboard_rook_attacks(white_king_sq, all_pieces) : 0ULL;
    U64 b_queen_checks = b_bishop_checks | b_rook_checks;

    // Sliding piece alignment with enemy king
    U64 w_bishop_align = (black_king_sq >= 0) ? bitboard_bishop_attacks(black_king_sq, 0ULL) : 0ULL;
    U64 w_rook_align = (black_king_sq >= 0) ? bitboard_rook_attacks(black_king_sq, 0ULL) : 0ULL;
    U64 w_queen_align = w_bishop_align | w_rook_align;

    U64 b_bishop_align = (white_king_sq >= 0) ? bitboard_bishop_attacks(white_king_sq, 0ULL) : 0ULL;
    U64 b_rook_align = (white_king_sq >= 0) ? bitboard_rook_attacks(white_king_sq, 0ULL) : 0ULL;
    U64 b_queen_align = b_bishop_align | b_rook_align;

    int w_bishop_align_cnt = __builtin_popcountll(board->pieces[WHITE_BISHOP] & w_bishop_align);
    int w_rook_align_cnt = __builtin_popcountll(board->pieces[WHITE_ROOK] & w_rook_align);
    int w_queen_align_cnt = __builtin_popcountll(board->pieces[WHITE_QUEEN] & w_queen_align);

    int b_bishop_align_cnt = __builtin_popcountll(board->pieces[BLACK_BISHOP] & b_bishop_align);
    int b_rook_align_cnt = __builtin_popcountll(board->pieces[BLACK_ROOK] & b_rook_align);
    int b_queen_align_cnt = __builtin_popcountll(board->pieces[BLACK_QUEEN] & b_queen_align);

    score_param(&white_score, trace, BISHOP_ALIGNMENT_BONUS, w_bishop_align_cnt, true);
    score_param(&white_score, trace, ROOK_ALIGNMENT_BONUS, w_rook_align_cnt, true);
    score_param(&white_score, trace, QUEEN_ALIGNMENT_BONUS, w_queen_align_cnt, true);

    score_param(&black_score, trace, BISHOP_ALIGNMENT_BONUS, b_bishop_align_cnt, false);
    score_param(&black_score, trace, ROOK_ALIGNMENT_BONUS, b_rook_align_cnt, false);
    score_param(&black_score, trace, QUEEN_ALIGNMENT_BONUS, b_queen_align_cnt, false);

    for (int piece = 0; piece < PIECE_NB; ++piece)
    {
        if (piece == WHITE_PAWN || piece == BLACK_PAWN)
            continue;

        U64 bb = board->pieces[piece];
        int side = board_piece_color(piece);
        int type = board_piece_type(piece);
        U64 check_target_sqs = 0ULL;
        if (type == WHITE_KNIGHT)
            check_target_sqs = (side == WHITE) ? w_knight_checks : b_knight_checks;
        else if (type == WHITE_BISHOP)
            check_target_sqs = (side == WHITE) ? w_bishop_checks : b_bishop_checks;
        else if (type == WHITE_ROOK)
            check_target_sqs = (side == WHITE) ? w_rook_checks : b_rook_checks;
        else if (type == WHITE_QUEEN)
            check_target_sqs = (side == WHITE) ? w_queen_checks : b_queen_checks;

        U64 safe_squares = (side == WHITE) ? white_safe_squares : black_safe_squares;

        while (bb)
        {
            int square = bitboard_pop_lsb(&bb);
            U64 passed = (side == WHITE) ? white_passed_pawns : black_passed_pawns;
            U64 own_pawns = (side == WHITE) ? white_pawns : black_pawns;
            U64 enemy_king_ring = (side == WHITE) ? black_king_ring : white_king_ring;
            U64 own_king_ring = (side == WHITE) ? white_king_ring : black_king_ring;
            int *king_ring_attackers_mg = (side == WHITE) ? &black_king_ring_attackers_mg : &white_king_ring_attackers_mg;
            int *king_ring_attackers_eg = (side == WHITE) ? &black_king_ring_attackers_eg : &white_king_ring_attackers_eg;
            int *king_ring_defenders_mg = (side == WHITE) ? &white_king_ring_defenders_mg : &black_king_ring_defenders_mg;
            int *king_ring_defenders_eg = (side == WHITE) ? &white_king_ring_defenders_eg : &black_king_ring_defenders_eg;
            bool is_hanging = (((side == WHITE) ? white_hanging_mask : black_hanging_mask) & (1ULL << square)) != 0;
            U64 outposts = (side == WHITE) ? white_outposts : black_outposts;
            U64 enemy_pawn_attacks = (side == WHITE) ? black_pawn_attacks : white_pawn_attacks;

            Score value = evaluate_piece(board, piece, square, passed, own_pawns, NULL, NULL, all_pieces, all_pawns, white_central_blocked_mask, black_central_blocked_mask, knight_open_position_penalty_mg, knight_open_position_penalty_eg, enemy_king_ring, king_ring_attackers_mg, king_ring_attackers_eg, own_king_ring, king_ring_defenders_mg, king_ring_defenders_eg, is_hanging, outposts, enemy_pawn_attacks, check_target_sqs, safe_squares, trace);

            if (side == WHITE)
            {
                white_score.mg += value.mg;
                white_score.eg += value.eg;
            }
            else
            {
                black_score.mg += value.mg;
                black_score.eg += value.eg;
            }
        }
    }

    // Safe Promotion Path for passed pawns
    if ((eval_parameters_mg[PASSED_PAWN_SAFE_PATH] | eval_parameters_eg[PASSED_PAWN_SAFE_PATH]) != 0 || trace != NULL)
    {
        U64 occ = board->occupancy[BOTH];

        U64 w_passers = white_passed_pawns;
        if (w_passers)
        {
            U64 bp_attacks = black_pawn_attacks;
            U64 bk_attacks = bitboard_king_attacks(board->king_square[BLACK]);
            U64 b_knights = board->pieces[BLACK_KNIGHT];
            U64 b_diag = board->pieces[BLACK_BISHOP] | board->pieces[BLACK_QUEEN];
            U64 b_ortho = board->pieces[BLACK_ROOK] | board->pieces[BLACK_QUEEN];

            while (w_passers)
            {
                int square = bitboard_pop_lsb(&w_passers);
                U64 path = bitboard_pawn_push_path_mask(WHITE, square);
                if ((path & occ) == 0 && (path & bp_attacks) == 0 && (path & bk_attacks) == 0)
                {
                    bool safe = true;
                    U64 kn = b_knights;
                    while (kn)
                    {
                        if (bitboard_knight_attacks(bitboard_pop_lsb(&kn)) & path)
                        {
                            safe = false;
                            break;
                        }
                    }
                    if (safe)
                    {
                        U64 diag = b_diag;
                        while (diag)
                        {
                            if (bitboard_bishop_attacks(bitboard_pop_lsb(&diag), occ) & path)
                            {
                                safe = false;
                                break;
                            }
                        }
                    }
                    if (safe)
                    {
                        U64 ortho = b_ortho;
                        while (ortho)
                        {
                            if (bitboard_rook_attacks(bitboard_pop_lsb(&ortho), occ) & path)
                            {
                                safe = false;
                                break;
                            }
                        }
                    }
                    if (safe)
                    {
                        int scale = rank_of(square) + 1 - (board->side != WHITE);
                        score_param(&white_score, trace, PASSED_PAWN_SAFE_PATH, scale, true);
                    }
                }
            }
        }

        U64 b_passers = black_passed_pawns;
        if (b_passers)
        {
            U64 wp_attacks = white_pawn_attacks;
            U64 wk_attacks = bitboard_king_attacks(board->king_square[WHITE]);
            U64 w_knights = board->pieces[WHITE_KNIGHT];
            U64 w_diag = board->pieces[WHITE_BISHOP] | board->pieces[WHITE_QUEEN];
            U64 w_ortho = board->pieces[WHITE_ROOK] | board->pieces[WHITE_QUEEN];

            while (b_passers)
            {
                int square = bitboard_pop_lsb(&b_passers);
                U64 path = bitboard_pawn_push_path_mask(BLACK, square);
                if ((path & occ) == 0 && (path & wp_attacks) == 0 && (path & wk_attacks) == 0)
                {
                    bool safe = true;
                    U64 kn = w_knights;
                    while (kn)
                    {
                        if (bitboard_knight_attacks(bitboard_pop_lsb(&kn)) & path)
                        {
                            safe = false;
                            break;
                        }
                    }
                    if (safe)
                    {
                        U64 diag = w_diag;
                        while (diag)
                        {
                            if (bitboard_bishop_attacks(bitboard_pop_lsb(&diag), occ) & path)
                            {
                                safe = false;
                                break;
                            }
                        }
                    }
                    if (safe)
                    {
                        U64 ortho = w_ortho;
                        while (ortho)
                        {
                            if (bitboard_rook_attacks(bitboard_pop_lsb(&ortho), occ) & path)
                            {
                                safe = false;
                                break;
                            }
                        }
                    }
                    if (safe)
                    {
                        int scale = 8 - rank_of(square) - (board->side != BLACK);
                        score_param(&black_score, trace, PASSED_PAWN_SAFE_PATH, scale, false);
                    }
                }
            }
        }
    }

    int net_white_attackers_mg = white_king_ring_attackers_mg - white_king_ring_defenders_mg;
    if (net_white_attackers_mg < 0)
        net_white_attackers_mg = 0;

    int net_white_attackers_eg = white_king_ring_attackers_eg - white_king_ring_defenders_eg;
    if (net_white_attackers_eg < 0)
        net_white_attackers_eg = 0;

    int net_black_attackers_mg = black_king_ring_attackers_mg - black_king_ring_defenders_mg;
    if (net_black_attackers_mg < 0)
        net_black_attackers_mg = 0;

    int net_black_attackers_eg = black_king_ring_attackers_eg - black_king_ring_defenders_eg;
    if (net_black_attackers_eg < 0)
        net_black_attackers_eg = 0;

    white_score.mg -= (net_white_attackers_mg * net_white_attackers_mg) >> 6; // Quadratic penalty
    black_score.mg -= (net_black_attackers_mg * net_black_attackers_mg) >> 6;

    white_score.eg -= (net_white_attackers_eg * net_white_attackers_eg) >> 6;
    black_score.eg -= (net_black_attackers_eg * net_black_attackers_eg) >> 6;

    // Apply Hanging Piece Penalty
    if (board->side == WHITE)
    {
        score_param(&white_score, trace, HANGING_PIECE_STM_PENALTY, -white_hanging_penalty_sum, true);
        score_param(&black_score, trace, HANGING_PIECE_NSTM_PENALTY, -black_hanging_penalty_sum, false);
    }
    else
    {
        score_param(&black_score, trace, HANGING_PIECE_STM_PENALTY, -black_hanging_penalty_sum, false);
        score_param(&white_score, trace, HANGING_PIECE_NSTM_PENALTY, -white_hanging_penalty_sum, true);
    }

    // Bishop Pair Bonus
    U64 white_bishops = board->pieces[WHITE_BISHOP];
    int has_white_bishop_pair = (white_bishops & (white_bishops - 1)) != 0;
    if (has_white_bishop_pair)
        score_param(&white_score, trace, BISHOP_PAIR_BONUS, 1, true);

    U64 black_bishops = board->pieces[BLACK_BISHOP];
    int has_black_bishop_pair = (black_bishops & (black_bishops - 1)) != 0;
    if (has_black_bishop_pair)
        score_param(&black_score, trace, BISHOP_PAIR_BONUS, 1, false);

    // Unless the position is zugzwang, having a move is often better. Zugzwang more likely in endgames
    if (board->side == WHITE)
    {
        score_param(&white_score, trace, TEMPO_BONUS, 1, true);
    }
    else
    {
        score_param(&black_score, trace, TEMPO_BONUS, 1, false);
    }

    // Secret Queen bonus
    if (board->sq_square[WHITE] >= 0)
    {
        white_score.mg += SECRET_QUEEN_BONUS;
        white_score.eg += SECRET_QUEEN_BONUS;
    }
    if (board->sq_square[BLACK] >= 0)
    {
        black_score.mg += SECRET_QUEEN_BONUS;
        black_score.eg += SECRET_QUEEN_BONUS;
    }

    int mg_total = white_score.mg - black_score.mg + pawn_score.mg;
    int eg_total = white_score.eg - black_score.eg + pawn_score.eg;

    int eg_scale = SCALE_NORMAL;
    if (phase >= 512)
    {
        if (eg_entry != NULL && eg_entry->scale_fn != NULL)
        {
            eg_scale = eg_entry->scale_fn(board, eg_entry->strong_side);
        }
        else if (is_ocb(board))
        {
            eg_scale = eval_parameters_eg[OCB_SCALE];
        }
    }

    if (eg_scale != SCALE_NORMAL)
    {
        eg_total = (eg_total * eg_scale) >> 8;
    }

    // Phase Interpolation, >> 10 lets us do /1024 very quickly, hence why 1024 is used instead of 1000
    int final_score = ((1024 - phase) * mg_total + phase * eg_total) >> 10;

    // Cap evaluation to avoid overlap with mate scores
    int max_eval = MATE_SCORE - MAX_PLY_DEPTH;
    if (final_score > max_eval)
    {
        final_score = max_eval;
    }
    else if (final_score < -max_eval)
    {
        final_score = -max_eval;
    }

    return board->side == WHITE ? final_score : -final_score;
}

int evaluate_position(Board *board)
{
    return evaluate_internal(board, NULL);
}

/* ==============================================================================
 * PYTHON BRIDGE INTERFACE
 * ============================================================================== */

static void apply_evaluation_weights(const int *weights)
{
    if (weights == NULL)
    {
        if (!eval_initialised)
        {
            init_eval();
        }
        return;
    }

    bool weights_changed = false;
    int offset = 0;

    for (int i = 0; i < 6; ++i)
    {
        if (base_piece_values_mg[i] != weights[offset])
        {
            base_piece_values_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < 6; ++i)
    {
        if (base_piece_values_eg[i] != weights[offset])
        {
            base_piece_values_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    set_materialism(100);

    for (int i = 0; i < NUM_EVAL_PARAMS; ++i)
    {
        if (eval_parameters_mg[i] != weights[offset])
        {
            eval_parameters_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < NUM_EVAL_PARAMS; ++i)
    {
        if (eval_parameters_eg[i] != weights[offset])
        {
            eval_parameters_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    for (int i = 0; i < 6; ++i)
    {
        if (passed_pawn_rank_bonus_mg[i] != weights[offset])
        {
            passed_pawn_rank_bonus_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < 6; ++i)
    {
        if (passed_pawn_rank_bonus_eg[i] != weights[offset])
        {
            passed_pawn_rank_bonus_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    for (int i = 0; i < 6; ++i)
    {
        if (phalanx_pawn_rank_bonus_mg[i] != weights[offset])
        {
            phalanx_pawn_rank_bonus_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < 6; ++i)
    {
        if (phalanx_pawn_rank_bonus_eg[i] != weights[offset])
        {
            phalanx_pawn_rank_bonus_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    for (int i = 0; i < 5; ++i)
    {
        if (piece_attack_weights_mg[i] != weights[offset])
        {
            piece_attack_weights_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < 5; ++i)
    {
        if (piece_attack_weights_eg[i] != weights[offset])
        {
            piece_attack_weights_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    for (int i = 0; i < 5; ++i)
    {
        if (piece_defense_weights_mg[i] != weights[offset])
        {
            piece_defense_weights_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < 5; ++i)
    {
        if (piece_defense_weights_eg[i] != weights[offset])
        {
            piece_defense_weights_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    for (int i = 0; i < 16; ++i)
    {
        if (check_bonus_mg[i] != weights[offset])
        {
            check_bonus_mg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }
    for (int i = 0; i < 16; ++i)
    {
        if (check_bonus_eg[i] != weights[offset])
        {
            check_bonus_eg[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    for (int i = 0; i < 4; ++i)
    {
        if (endgame_contribution_weights[i] != weights[offset])
        {
            endgame_contribution_weights[i] = weights[offset];
            weights_changed = true;
        }
        offset++;
    }

    if (weights_changed || !eval_initialised)
    {
        init_eval();
    }
}

static PositionFeatures *tuning_features = NULL;

static void extract_position_features(const Board *board, PositionFeatures *feat)
{
    memset(feat, 0, sizeof(PositionFeatures));
    if (board == NULL)
        return;
    evaluate_internal((Board *)board, feat);
}

static inline uint64_t compute_phase_reciprocal(const int *weights)
{
    const int *ec_w = &weights[88 + 2 * NUM_EVAL_PARAMS];
    int initial_piece_value = 4 * ec_w[0] + 4 * ec_w[1] + 4 * ec_w[2] + 2 * ec_w[3];
    if (initial_piece_value <= 0)
        return 0;
    return ((1024ULL << 32) + (initial_piece_value / 2)) / initial_piece_value;
}

static inline int fast_eval_from_features(const PositionFeatures *feat, const int *weights, uint64_t phase_reciprocal)
{
    const int *pw_mg = &weights[0];
    const int *pw_eg = &weights[6];
    const int *ep_mg = &weights[12];
    const int *ep_eg = &weights[12 + NUM_EVAL_PARAMS];
    const int *pp_mg = &weights[12 + 2 * NUM_EVAL_PARAMS];
    const int *pp_eg = &weights[18 + 2 * NUM_EVAL_PARAMS];
    const int *px_mg = &weights[24 + 2 * NUM_EVAL_PARAMS];
    const int *px_eg = &weights[30 + 2 * NUM_EVAL_PARAMS];
    const int *at_mg = &weights[36 + 2 * NUM_EVAL_PARAMS];
    const int *at_eg = &weights[41 + 2 * NUM_EVAL_PARAMS];
    const int *df_mg = &weights[46 + 2 * NUM_EVAL_PARAMS];
    const int *df_eg = &weights[51 + 2 * NUM_EVAL_PARAMS];
    const int *cb_mg = &weights[56 + 2 * NUM_EVAL_PARAMS];
    const int *cb_eg = &weights[72 + 2 * NUM_EVAL_PARAMS];
    const int *ec_w = &weights[88 + 2 * NUM_EVAL_PARAMS];

    int total_piece_value =
        feat->total_pieces[0] * ec_w[0] +
        feat->total_pieces[1] * ec_w[1] +
        feat->total_pieces[2] * ec_w[2] +
        feat->total_pieces[3] * ec_w[3];

    int phase = 1024 - (int)(((uint64_t)total_piece_value * phase_reciprocal + (1ULL << 31)) >> 32);
    if (phase < 0)
        phase = 0;
    else if (phase > 1024)
        phase = 1024;

    if (phase >= 512 && feat->is_special_eval)
    {
        return feat->special_eval_score;
    }

    int mg_total = 0;
    int eg_total = 0;

    // 1. Piece material (Pawns, Knights, Bishops, Rooks, Queens)
    for (int i = 0; i < 5; ++i)
    {
        mg_total += pw_mg[i] * feat->piece_counts[i];
        eg_total += pw_eg[i] * feat->piece_counts[i];
    }

    // 2. Passed pawn rank bonus
    for (int r = 0; r < 6; ++r)
    {
        mg_total += pp_mg[r] * feat->passed_pawn_counts[r];
        eg_total += pp_eg[r] * feat->passed_pawn_counts[r];
    }

    // 3. Phalanx pawn rank bonus
    for (int r = 0; r < 6; ++r)
    {
        mg_total += px_mg[r] * feat->phalanx_pawn_counts[r];
        eg_total += px_eg[r] * feat->phalanx_pawn_counts[r];
    }

    // 4. General evaluation parameters
    for (int p = 0; p < NUM_EVAL_PARAMS; ++p)
    {
        mg_total += ep_mg[p] * feat->eval_param_counts_mg[p];
        eg_total += ep_eg[p] * feat->eval_param_counts_eg[p];
    }

    // 5. King safety
    int w_atk_mg = 0, w_atk_eg = 0, w_def_mg = 0, w_def_eg = 0;
    int b_atk_mg = 0, b_atk_eg = 0, b_def_mg = 0, b_def_eg = 0;

    for (int i = 0; i < 5; ++i)
    {
        w_atk_mg += at_mg[i] * feat->white_attackers[i];
        w_atk_eg += at_eg[i] * feat->white_attackers[i];
        w_def_mg += df_mg[i] * feat->white_defenders[i];
        w_def_eg += df_eg[i] * feat->white_defenders[i];

        b_atk_mg += at_mg[i] * feat->black_attackers[i];
        b_atk_eg += at_eg[i] * feat->black_attackers[i];
        b_def_mg += df_mg[i] * feat->black_defenders[i];
        b_def_eg += df_eg[i] * feat->black_defenders[i];
    }

    int net_w_mg = w_atk_mg - w_def_mg;
    if (net_w_mg < 0)
        net_w_mg = 0;
    int net_w_eg = w_atk_eg - w_def_eg;
    if (net_w_eg < 0)
        net_w_eg = 0;
    int net_b_mg = b_atk_mg - b_def_mg;
    if (net_b_mg < 0)
        net_b_mg = 0;
    int net_b_eg = b_atk_eg - b_def_eg;
    if (net_b_eg < 0)
        net_b_eg = 0;

    mg_total -= (net_w_mg * net_w_mg) >> 6;
    mg_total += (net_b_mg * net_b_mg) >> 6;
    eg_total -= (net_w_eg * net_w_eg) >> 6;
    eg_total += (net_b_eg * net_b_eg) >> 6;

    // 6. Check bonuses
    for (int i = 0; i < 16; ++i)
    {
        mg_total += cb_mg[i] * feat->check_bonus_counts[i];
        eg_total += cb_eg[i] * feat->check_bonus_counts[i];
    }

    // 7. Scale and phase interpolation
    int eg_scale = 256;
    if (phase >= 512)
    {
        if (feat->custom_eg_scale != 256)
        {
            eg_scale = feat->custom_eg_scale;
        }
        else if (feat->is_ocb)
        {
            eg_scale = ep_eg[20];
        }
    }

    if (eg_scale != 256)
    {
        eg_total = (eg_total * eg_scale) >> 8;
    }

    int final_score = ((1024 - phase) * mg_total + phase * eg_total) >> 10;
    if (final_score > 30000)
        final_score = 30000;
    else if (final_score < -30000)
        final_score = -30000;

    return (feat->side_to_move == 1) ? final_score : -final_score;
}

static Board *tuning_boards = NULL;
static double *tuning_targets = NULL;
static int tuning_dataset_size = 0;

void free_tuning_dataset(void)
{
    if (tuning_boards != NULL)
    {
        free(tuning_boards);
        tuning_boards = NULL;
    }
    if (tuning_features != NULL)
    {
        free(tuning_features);
        tuning_features = NULL;
    }
    if (tuning_targets != NULL)
    {
        free(tuning_targets);
        tuning_targets = NULL;
    }
    tuning_dataset_size = 0;
}

int get_tuning_dataset_size(void)
{
    return tuning_dataset_size;
}

int init_tuning_dataset(const char *dataset_path)
{
    free_tuning_dataset();

    bitboard_init_tables();
    zobrist_init();
    if (!eval_initialised)
    {
        init_eval();
    }

    FILE *f = fopen(dataset_path, "r");
    if (!f)
    {
        return -1;
    }

    int capacity = 100000;
    tuning_boards = (Board *)malloc(capacity * sizeof(Board));
    tuning_features = (PositionFeatures *)malloc(capacity * sizeof(PositionFeatures));
    tuning_targets = (double *)malloc(capacity * sizeof(double));
    if (!tuning_boards || !tuning_features || !tuning_targets)
    {
        fclose(f);
        free_tuning_dataset();
        return -1;
    }

    char line[512];
    int count = 0;

    while (fgets(line, sizeof(line), f))
    {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == ' '))
        {
            line[--len] = '\0';
        }
        if (len == 0)
            continue;

        char *first_comma = strchr(line, ',');
        if (!first_comma)
            continue;
        *first_comma = '\0';
        char *fen = line;

        char *second_comma = strchr(first_comma + 1, ',');
        double target_cp = 0.0;
        if (second_comma)
        {
            target_cp = atof(second_comma + 1);
        }
        else
        {
            target_cp = atof(first_comma + 1);
        }

        if (count >= capacity)
        {
            capacity *= 2;
            Board *nb = (Board *)realloc(tuning_boards, capacity * sizeof(Board));
            PositionFeatures *nf = (PositionFeatures *)realloc(tuning_features, capacity * sizeof(PositionFeatures));
            double *nt = (double *)realloc(tuning_targets, capacity * sizeof(double));
            if (!nb || !nf || !nt)
            {
                if (nb)
                    tuning_boards = nb;
                if (nf)
                    tuning_features = nf;
                if (nt)
                    tuning_targets = nt;
                break;
            }
            tuning_boards = nb;
            tuning_features = nf;
            tuning_targets = nt;
        }

        board_clear(&tuning_boards[count]);
        if (board_set_fen(&tuning_boards[count], fen))
        {
            tuning_targets[count] = 1.0 / (1.0 + exp(-target_cp * 0.00575646273248511421));
            extract_position_features(&tuning_boards[count], &tuning_features[count]);
            count++;
        }
    }

    fclose(f);
    tuning_dataset_size = count;
    return count;
}

double calculate_tuning_mse(const int *weights)
{
    if (tuning_dataset_size <= 0 || tuning_features == NULL)
    {
        return 0.0;
    }

    uint64_t phase_reciprocal = compute_phase_reciprocal(weights);
    double total_loss = 0.0;
#pragma omp parallel for reduction(+ : total_loss) schedule(static)
    for (int i = 0; i < tuning_dataset_size; ++i)
    {
        int relative_score = fast_eval_from_features(&tuning_features[i], weights, phase_reciprocal);
        int white_score = (tuning_features[i].side_to_move == 1) ? relative_score : -relative_score;
        double cp = (double)white_score / 10.0;
        double pred_wp = 1.0 / (1.0 + exp(-cp * 0.00575646273248511421));
        double err = pred_wp - tuning_targets[i];
        total_loss += err * err;
    }

    return total_loss / (double)tuning_dataset_size;
}

void get_tuning_evaluations(const int *weights, double *out_cep_wp)
{
    if (tuning_dataset_size <= 0 || tuning_features == NULL || out_cep_wp == NULL)
    {
        return;
    }

    uint64_t phase_reciprocal = compute_phase_reciprocal(weights);
#pragma omp parallel for schedule(static)
    for (int i = 0; i < tuning_dataset_size; ++i)
    {
        int relative_score = fast_eval_from_features(&tuning_features[i], weights, phase_reciprocal);
        int white_score = (tuning_features[i].side_to_move == 1) ? relative_score : -relative_score;
        double cp = (double)white_score / 10.0;
        out_cep_wp[i] = 1.0 / (1.0 + exp(-cp * 0.00575646273248511421));
    }
}

int evaluate_position_with_weights(const char *fen, const int *weights)
{
    apply_evaluation_weights(weights);

    Board board;
    board_init(&board);

    if (!board_set_fen(&board, fen))
    {
        return 0;
    }

    // 3. Check for theoretical material draws or 50-move rule
    if (board_is_draw(&board, NULL, 0, false))
    {
        return 0;
    }

    // 4. Generate pseudo-legal moves and check for legal moves (checkmate / stalemate detection)
    MoveList list;
    movegen_generate_pseudo_legal(&board, &list);

    U64 pinned = board.pinned_mask;
    U64 checkers = board.checkers;
    bool has_legal_move = false;

    for (int i = 0; i < list.count; i++)
    {
        if (board_is_move_legal(&board, list.moves[i], pinned, checkers))
        {
            has_legal_move = true;
            break;
        }
    }

    if (!has_legal_move)
    {
        if (checkers != 0)
        {
            // Checkmate: return White-centric mate score
            return (board.side == WHITE) ? -MATE_SCORE : MATE_SCORE;
        }
        else
        {
            // Stalemate: draw score
            return 0;
        }
    }

    // 5. Calculate relative score from evaluation function
    int relative_score = evaluate_position(&board);

    // 6. Convert perspective (White-centric)
    int final_score = relative_score;
    if (board.side == BLACK)
    {
        final_score = -final_score;
    }

    return final_score;
}
