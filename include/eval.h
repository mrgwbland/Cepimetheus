#ifndef EVAL_H
#define EVAL_H

#define MATE_SCORE 32000

#include "board.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum
{
    EVAL_TERMINAL_NONE = 0,
    EVAL_TERMINAL_STALEMATE,
    EVAL_TERMINAL_CHECKMATE,
} EvalTerminalState;

EvalTerminalState eval_terminal_state(const Board *board, bool has_legal_move);
int eval_terminal_score(EvalTerminalState terminal_state, int ply);
void init_eval(void);
int evaluate_position(Board *board);
void debug_eval(const Board *board);
U64 board_pawn_key(const Board *board);
bool is_material_draw(const Board *board);

#endif
