#ifndef EVAL_H
#define EVAL_H

#define MATE_SCORE 32000
#define NN_HL_SIZE 64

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

typedef struct
{
    int16_t values[2][NN_HL_SIZE];
} HiddenLayer;

void init_eval(void);
void hl_init(const Board *board, HiddenLayer *hl, int perspective);
void acc_make_move(const HiddenLayer *prev,
                  HiddenLayer *new,
                  const Board *board,
                  Move move,
                  int captured_piece);
int evaluate_position(const Board *board, const HiddenLayer *hl);
void debug_eval(const Board *board);
U64 board_pawn_key(const Board *board);
bool is_material_draw(const Board *board);

#endif
