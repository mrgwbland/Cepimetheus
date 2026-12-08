#include "eval.h"
#include "tt.h"

#include <stddef.h>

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
}

int evaluate_position(Board *board)
{
    static const int piece_values[5] = {100, 300, 330, 500, 900};

    int score = 0;
    for (int pt = 0; pt < 5; ++pt)
    {
        int w_count = __builtin_popcountll(board->pieces[WHITE_PAWN + pt]);
        int b_count = __builtin_popcountll(board->pieces[BLACK_PAWN + pt]);
        score += (w_count - b_count) * piece_values[pt];
    }

    int max_eval = MATE_SCORE - MAX_PLY_DEPTH;
    if (score > max_eval)
        score = max_eval;
    else if (score < -max_eval)
        score = -max_eval;

    return board->side == WHITE ? score : -score;
}
