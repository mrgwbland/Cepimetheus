#include "eval.h"
#include "tt.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define NN_INPUT_SIZE 768 // 64 squares * 6 piece types * 2 colours
#define NN_HL_SIZE 64
#define NN_QA 255
#define NN_QB 64
#define NN_SCALE 400

typedef struct
{
    int16_t l0w[NN_INPUT_SIZE][NN_HL_SIZE]; // Weights for each input feature to each HL neuron
    int16_t l0b[NN_HL_SIZE]; // Biases for each HL neuron
    int16_t l1w[NN_HL_SIZE]; // Weights from each HL neuron to the output neuon
    int16_t l1b; // Bias for the output neuron
} NN;

static NN nn;

#include "net.h"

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

// Legally drawn endgame
bool is_material_draw(const Board *board)
{
    U64 pawns = board->pieces[WHITE_PAWN] | board->pieces[BLACK_PAWN];
    if (pawns != 0)
        return false;

    U64 queens = board->pieces[WHITE_QUEEN] | board->pieces[BLACK_QUEEN];
    U64 rooks = board->pieces[WHITE_ROOK] | board->pieces[BLACK_ROOK];
    if (queens != 0 || rooks != 0)
        return false;

    U64 w_minors = board->pieces[WHITE_KNIGHT] | board->pieces[WHITE_BISHOP];
    U64 b_minors = board->pieces[BLACK_KNIGHT] | board->pieces[BLACK_BISHOP];

    int w_count = __builtin_popcountll(w_minors);
    int b_count = __builtin_popcountll(b_minors);

    // K vs K
    if (w_count == 0 && b_count == 0)
        return true;

    // KB vs K, KN vs K, KNN vs K
    if ((w_count <= 2 && b_count == 0) || (b_count <= 2 && w_count == 0))
    {
        if (w_count == 2)
        {
            if (board->pieces[WHITE_BISHOP] != 0 && board->pieces[WHITE_KNIGHT] != 0)
                return false; // KBN vs K is winning
            if (__builtin_popcountll(board->pieces[WHITE_BISHOP]) == 2)
                return false; // KBB vs K is winning
            return true;      // KNN vs K is draw
        }
        if (b_count == 2)
        {
            if (board->pieces[BLACK_BISHOP] != 0 && board->pieces[BLACK_KNIGHT] != 0)
                return false;
            if (__builtin_popcountll(board->pieces[BLACK_BISHOP]) == 2)
                return false;
            return true;
        }
        return true; // KB vs K or KN vs K
    }

    // 1 minor vs 1 minor (KB vs KB, KN vs KN, KB vs KN)
    if (w_count == 1 && b_count == 1)
        return true;

    return false;
}

EvalTerminalState eval_terminal_state(const Board *board, bool has_legal_move)
{
    if (board == NULL || has_legal_move == true)
        return EVAL_TERMINAL_NONE;
    return board_is_in_check(board, board->side) ? EVAL_TERMINAL_CHECKMATE : EVAL_TERMINAL_STALEMATE;
}

int eval_terminal_score(EvalTerminalState terminal_state, int ply)
{
    switch (terminal_state)
    {
    case EVAL_TERMINAL_CHECKMATE:
        return -MATE_SCORE + ply;
    case EVAL_TERMINAL_STALEMATE:
    case EVAL_TERMINAL_NONE:
    default:
        return 0;
    }
}

void init_eval(void)
{
    // Load weights and biases from the raw net data
    const uint8_t *ptr = raw_net_data;
    memcpy(nn.l0w, ptr, sizeof(nn.l0w));
    ptr += sizeof(nn.l0w);
    memcpy(nn.l0b, ptr, sizeof(nn.l0b));
    ptr += sizeof(nn.l0b);
    memcpy(nn.l1w, ptr, sizeof(nn.l1w));
    ptr += sizeof(nn.l1w);
    memcpy(&nn.l1b, ptr, sizeof(nn.l1b));
}

static inline int32_t screlu(int16_t x)
{
    int32_t clamped = x < 0 ? 0 : (x > NN_QA ? NN_QA : x);
    return clamped * clamped;
}

static int evaluate_internal(const Board *board, bool debug)
{
    int16_t hl_neurons[NN_HL_SIZE];
    int active_indices[32];
    int active_count = 0;

    for (int i = 0; i < NN_HL_SIZE; ++i)
        hl_neurons[i] = nn.l0b[i]; // Biases represent the starting value of each neuron

    const int flip = board->side == WHITE ? 0 : 56;
    const int w_shift = board->side == WHITE ? 0 : 6;
    const int b_shift = board->side == WHITE ? 0 : -6;

    // For each white piece add its weights to the hl neurons
    U64 white_occ = board->occupancy[WHITE];
    while (white_occ)
    {
        int sq = bitboard_pop_lsb(&white_occ);
        int idx = (board->squares[sq] + w_shift) * 64 + (sq ^ flip);

        if (debug && active_count < 32)
            active_indices[active_count++] = idx;

        // Mutate each hl neuron by corresponding weight
        for (int i = 0; i < NN_HL_SIZE; ++i)
            hl_neurons[i] += nn.l0w[idx][i];
    }

    // For each black piece add its weights to the hl neurons
    U64 black_occ = board->occupancy[BLACK];
    while (black_occ)
    {
        int sq = bitboard_pop_lsb(&black_occ);
        int idx = (board->squares[sq] + b_shift) * 64 + (sq ^ flip);

        if (debug && active_count < 32)
            active_indices[active_count++] = idx;

        for (int i = 0; i < NN_HL_SIZE; ++i)
            hl_neurons[i] += nn.l0w[idx][i];
    }

    // Apply activation function (screlu)
    int64_t sum = 0;
    for (int i = 0; i < NN_HL_SIZE; ++i)
        sum += (int64_t)screlu(hl_neurons[i]) * nn.l1w[i];

    // Calculate final score (cp)
    int score = (int)(((sum / NN_QA + nn.l1b) * NN_SCALE) / (NN_QA * NN_QB));

    int max_eval = MATE_SCORE - MAX_PLY_DEPTH;
    if (score > max_eval)
        score = max_eval;
    else if (score < -max_eval)
        score = -max_eval;

    if (debug)
    {
        printf("First 16 HL biases:");
        for (int i = 0; i < 16; ++i)
            printf(" %d", nn.l0b[i]);
        printf("\nOutput neuron bias: %d\n", nn.l1b);
        printf("Active indices:");
        for (int i = 0; i < active_count; ++i)
            printf(" %d", active_indices[i]);
        printf("\nFirst 16 accumulator values:");
        for (int i = 0; i < 16; ++i)
            printf(" %d", hl_neurons[i]);
        printf("\nUnscaled eval without output bias: %lld\n", (long long)sum);
        printf("Final evaluation: %d cp\n", score);
        fflush(stdout);
    }

    return score;
}

int evaluate_position(Board *board)
{
    return evaluate_internal(board, false);
}

void debug_eval(const Board *board)
{
    evaluate_internal(board, true);
}
