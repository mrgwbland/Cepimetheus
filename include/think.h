#ifndef THINK_H
#define THINK_H

#include "movegen.h"
#include "search.h"
#include <stddef.h>

typedef struct SearchOptions
{
    int overhead_ms;
    int multipv;
    int hash_power;
    int threads;
    bool lichess_draw_rules;
    bool display_currmove;
    bool silent;
    bool ponder;
} SearchOptions;

typedef struct SearchLimits
{
    int depth;
    int nodes;
    int movetime_ms;
    int wtime_ms;
    int btime_ms;
    int winc_ms;
    int binc_ms;
    int movestogo;
    bool has_clock_time;
    bool infinite;
    bool ponder;
    Move search_moves[256];
    int search_move_count;
    bool has_search_moves;
} SearchLimits;

Move think(Board *board,
           const SearchLimits *limits,
           const SearchOptions *options,
           const RepetitionHistory *history,
           volatile bool *stop_signal,
           volatile bool *ignore_limits,
           unsigned long long *out_nodes,
           SearchResult *out_result,
           SearchContext *context);

void get_score_string(int score, char *buffer, size_t size);
long long current_time_ms(void);
// Time management parameters
extern TUNE_VAR time_soft_divisor;
extern TUNE_VAR time_hard_divisor;
extern TUNE_VAR time_scale_min_depth;
extern TUNE_VAR time_node_scale;

#endif
