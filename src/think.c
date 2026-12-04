#include "think.h"
#include "../include/search.h"
#include "../include/eval.h"
#include "thread.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sys/time.h>
#include <unistd.h>
#endif

TUNE_VAR asp_min_depth = 5;
TUNE_VAR asp_initial_delta = 229;
TUNE_VAR asp_growth_factor = 153;

TUNE_VAR time_soft_divisor = 30;
TUNE_VAR time_hard_divisor = 5;
TUNE_VAR time_scale_min_depth = 8;
TUNE_VAR time_node_scale = 167;

static int score_to_cp(int score)
{
    if (score >= 0)
    {
        return score / 10;
    }

    return score / 10;
}

void get_score_string(int score, char *buffer, size_t size)
{
    int abs_score = score >= 0 ? score : -score;
    if (abs_score > MATE_SCORE - 256)
    {
        int depth = (MATE_SCORE - abs_score + 1) / 2;
        if (score < 0)
        {
            snprintf(buffer, size, "mate -%d", depth);
        }
        else
        {
            snprintf(buffer, size, "mate %d", depth);
        }
    }
    else
    {
        snprintf(buffer, size, "cp %d", score_to_cp(score));
    }
}

static void print_move_info(int depth, int move_number, Move move, const Board *board)
{
    char move_buffer[6];
    move_to_string(move, board, move_buffer);
    printf("info depth %d currmove %s currmovenumber %d\n",
           depth,
           move_buffer,
           move_number);
    fflush(stdout);
}

static void print_move_info_callback(int depth,
                                     int move_number,
                                     Move move,
                                     void *user_data)
{
    const Board *board = (const Board *)user_data;
    print_move_info(depth, move_number, move, board);
}

long long current_time_ms(void)
{
#if defined(_WIN32)
    static LARGE_INTEGER frequency;
    static BOOL initialized = FALSE;
    if (!initialized)
    {
        QueryPerformanceFrequency(&frequency);
        initialized = TRUE;
    }
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (long long)((counter.QuadPart * 1000LL) / frequency.QuadPart);
#else
    struct timeval now;
    if (gettimeofday(&now, NULL) != 0)
    {
        return 0;
    }

    return (long long)now.tv_sec * 1000LL + (long long)now.tv_usec / 1000LL;
#endif
}

static unsigned long long compute_nps(unsigned long long nodes, long long elapsed_ms)
{
    if (elapsed_ms <= 0)
    {
        return nodes * 1000ULL;
    }

    return (nodes * 1000ULL) / (unsigned long long)elapsed_ms;
}

static void print_depth_info(int depth, int multipv, const SearchResult *result, const SearchStats *stats, long long elapsed_ms, const Board *board)
{
    unsigned long long nps = compute_nps(stats->nodes, elapsed_ms);
    char score_buffer[32];
    get_score_string(result->score, score_buffer, sizeof(score_buffer));
    printf("info depth %d multipv %d seldepth %d score %s nodes %llu nps %llu time %lld hashfull %d",
           depth,
           multipv,
           stats->seldepth,
           score_buffer,
           stats->nodes,
           nps,
           elapsed_ms,
           stats->hashfull);

    if (result->pv_length > 0)
    {
        printf(" pv");
        for (int i = 0; i < result->pv_length; ++i)
        {
            char move_buffer[6];
            move_to_string(result->pv[i], board, move_buffer);
            printf(" %s", move_buffer);
        }
    }

    printf("\n");
    fflush(stdout);
}

static int clamp_time_budget(int budget_ms)
{
    if (budget_ms < 10)
    {
        return 10;
    }

    return budget_ms;
}

static bool compute_clock_budget(const Board *board,
                                 const SearchLimits *limits,
                                 const SearchOptions *options,
                                 int *soft_budget_ms,
                                 int *hard_budget_ms)
{
    if (board == NULL || limits == NULL || soft_budget_ms == NULL || hard_budget_ms == NULL)
    {
        return false;
    }

    int overhead_ms = 50;
    if (options != NULL)
    {
        overhead_ms = options->overhead_ms;
    }

    int base_ms = 0;
    int increment_ms = 0;

    if (board->side == WHITE)
    {
        base_ms = limits->wtime_ms;
        increment_ms = limits->winc_ms;
    }
    else
    {
        base_ms = limits->btime_ms;
        increment_ms = limits->binc_ms;
    }

    int total_ms = base_ms + increment_ms;
    int soft_div = time_soft_divisor > 0 ? time_soft_divisor : 1;
    int hard_div = time_hard_divisor > 0 ? time_hard_divisor : 1;
    int soft_ms = (total_ms / soft_div) - overhead_ms;
    int hard_ms = (total_ms / hard_div) - overhead_ms;

    int limit_ms = base_ms - overhead_ms;
    if (hard_ms > limit_ms)
    {
        hard_ms = limit_ms;
    }

    if (soft_ms > hard_ms)
    {
        soft_ms = hard_ms;
    }

    *soft_budget_ms = clamp_time_budget(soft_ms);
    *hard_budget_ms = clamp_time_budget(hard_ms);
    return true;
}

static int compute_scaled_soft_limit(int base_soft_limit_ms,
                                     int depth,
                                     Move best_move,
                                     unsigned long long total_nodes,
                                     const SearchContext *context)
{
    if (depth < time_scale_min_depth || best_move == MOVE_NONE || context == NULL || total_nodes == 0)
    {
        return base_soft_limit_ms;
    }

    unsigned long long best_move_nodes = 0;
    for (int i = 0; i < context->root_moves.count; ++i)
    {
        if (context->root_moves.entries[i].move == best_move)
        {
            best_move_nodes = context->root_moves.entries[i].nodes;
            break;
        }
    }

    double node_frac = (double)best_move_nodes / (double)total_nodes;
    double scale = ((double)time_node_scale / 100.0) * (1.0 - node_frac); // Estimating that in a typical position the root node searches 1/3 of moves
    if (scale < 0.0)
    {
        scale = 0.0;
    }

    return (int)(base_soft_limit_ms * scale);
}

// Upon receiving "go" determine limits
static void search_control_init(SearchControl *control,
                                const Board *board,
                                const SearchLimits *limits,
                                const SearchOptions *options,
                                volatile bool *stop_signal,
                                volatile bool *ignore_limits)
{
    memset(control, 0, sizeof(*control));
    control->start_time_ms = current_time_ms();
    control->external_stop = stop_signal;
    control->ignore_limits = ignore_limits;

    control->max_depth = MAX_SEARCH_DEPTH;

    int overhead_ms = 50;
    if (options != NULL)
    {
        overhead_ms = options->overhead_ms;
    }

    if (limits->depth > 0)
    {
        control->max_depth = limits->depth;
    }

    if (limits->nodes > 0)
    {
        control->soft_nodes = limits->nodes;
    }

    if (limits->movetime_ms > 0)
    {
        int budget = clamp_time_budget(limits->movetime_ms - overhead_ms);
        control->has_time_limit = true;
        control->base_soft_ms = budget;
        control->hard_ms = budget;
        control->scale_soft_time = false;
    }
    else if (limits->has_clock_time)
    {
        int soft_budget = 0;
        int hard_budget = 0;
        if (compute_clock_budget(board, limits, options, &soft_budget, &hard_budget))
        {
            control->has_time_limit = true;
            control->base_soft_ms = soft_budget;
            control->hard_ms = hard_budget;
            control->scale_soft_time = true;
        }
    }
}

static bool search_should_stop_soft(const SearchControl *control,
                                    int depth,
                                    Move best_move,
                                    unsigned long long total_nodes,
                                    const SearchContext *context)
{
    if (control->ignore_limits != NULL && *control->ignore_limits)
    {
        return false;
    }

    if (control->soft_nodes > 0 && (total_nodes + smp_pool_nodes(context) > (unsigned long long)control->soft_nodes))
    {
        return true;
    }

    if (!control->has_time_limit)
    {
        return false;
    }

    long long elapsed_ms = current_time_ms() - control->start_time_ms;
    if (elapsed_ms < 0)
    {
        elapsed_ms = 0;
    }

    int soft_limit_ms = control->scale_soft_time
        ? compute_scaled_soft_limit(control->base_soft_ms, depth, best_move, total_nodes, context)
        : control->base_soft_ms;

    return elapsed_ms >= soft_limit_ms;
}

// For when searching infinite don't return even if search has exhausted all moves
static void search_wait(const SearchControl *control)
{
    if (control->ignore_limits != NULL)
    {
        while (*control->ignore_limits && (control->external_stop == NULL || !*control->external_stop))
        {
#if defined(_WIN32)
            Sleep(1);
#else
            usleep(1000);
#endif
        }
    }
}

Move think(Board *board,
           const SearchLimits *limits,
           const SearchOptions *options,
           const RepetitionHistory *history,
           volatile bool *stop_signal,
           volatile bool *ignore_limits,
           unsigned long long *out_nodes,
           SearchResult *out_result,
           SearchContext *context)
{
    if (board == NULL)
    {
        return MOVE_NONE;
    }

    SearchControl control;
    search_control_init(&control, board, limits, options, stop_signal, ignore_limits);

    SearchStats stats = {0ULL, 0, 0};

    int multipv = 1;
    if (options != NULL && options->multipv > 0)
    {
        multipv = options->multipv;
        if (multipv > 256)
        {
            multipv = 256;
        }
    }

    if (limits != NULL && limits->has_search_moves)
    {
        if (multipv > limits->search_move_count)
        {
            multipv = limits->search_move_count;
        }
    }

    RepetitionHistory search_history;
    repetition_history_init(&search_history);
    if (history != NULL)
    {
        search_history = *history;
    }

    SearchContext *search_context = context;
    bool local_context = false;
    if (search_context == NULL)
    {
        size_t hash_power = 20;
        if (options != NULL && options->hash_power >= 0)
        {
            hash_power = (size_t)options->hash_power;
        }
        search_context = search_context_create(hash_power, NULL, 0);
        local_context = true;
    }
    else
    {
        search_context_reset_search(search_context);
    }

    const Move *search_moves = (limits != NULL && limits->has_search_moves) ? limits->search_moves : NULL;
    int search_move_count = (limits != NULL && limits->has_search_moves) ? limits->search_move_count : 0;
    root_moves_init(&search_context->root_moves, board, search_moves, search_move_count, search_context);

    if (search_context->root_moves.count == 0)
    {
        EvalTerminalState terminal_state = eval_terminal_state(board, false);
        if (out_result != NULL)
        {
            out_result->score = (terminal_state != EVAL_TERMINAL_NONE) ? eval_terminal_score(terminal_state, 0) : 0;
            out_result->move = MOVE_NONE;
            out_result->pv_length = 0;
        }
        search_wait(&control);
        if (local_context && search_context != NULL)
        {
            search_context_destroy(search_context);
        }
        return MOVE_NONE;
    }

    if (multipv > search_context->root_moves.count)
    {
        multipv = search_context->root_moves.count;
    }

    SearchResult best_result = {0, MOVE_NONE, {0}, 0};
    int start_depth = 1 + (search_context->thread_index);
    atomic_store_explicit(&search_context->thread_nodes, 0ULL, memory_order_relaxed);

    if (search_context->thread_index == 0)
    {
        smp_pool_start(search_context, board, limits, options, &search_history);
    }

    // Iterative deepening: search depths start_depth through target_depth
    // Start depth used to stagger depths across threads
    for (int depth = start_depth; depth <= control.max_depth; ++depth)
    {
        if (control.stop || (stop_signal != NULL && *stop_signal))
        {
            break;
        }

        if (depth > start_depth)
        {
            if (best_result.move != MOVE_NONE && search_should_stop_soft(&control, depth - 1, best_result.move, stats.nodes, search_context))
            {
                break;
            }
            root_moves_seed_iteration(&search_context->root_moves);
        }

        bool lichess_draw_rules = (options != NULL) ? options->lichess_draw_rules : false;
        bool display_currmove = (options != NULL && options->display_currmove && !options->silent) &&
                                ((current_time_ms() - control.start_time_ms) >= 1000);
        Move excluded_root_moves[256] = {0};
        int excluded_root_move_count = 0;
        SearchResult depth_best_result = {0, MOVE_NONE, {0}, 0};

        for (int multipv_index = 0; multipv_index < multipv; ++multipv_index)
        {
            if (control.stop || (stop_signal != NULL && *stop_signal))
            {
                break;
            }

            control.stop = false;

            SearchResult result;
            int prev_score = search_context->root_moves.entries[multipv_index].previous_score;
            bool use_aspiration = (depth > start_depth && depth >= asp_min_depth && prev_score > -MATE_SCORE && prev_score < MATE_SCORE);

            if (use_aspiration)
            {
                int delta = asp_initial_delta;
                int alpha = prev_score - delta;
                int beta = prev_score + delta;

                if (alpha < -MATE_SCORE)
                    alpha = -MATE_SCORE;
                if (beta > MATE_SCORE)
                    beta = MATE_SCORE;

                while (1)
                {
                    result = search_root(board,
                                         depth,
                                         alpha,
                                         beta,
                                         &search_history,
                                         &stats,
                                         search_context,
                                         &control,
                                         display_currmove ? print_move_info_callback : NULL,
                                         (void *)board,
                                         lichess_draw_rules,
                                         excluded_root_moves,
                                         excluded_root_move_count,
                                         search_moves,
                                         search_move_count);

                    if (control.stop || result.move == MOVE_NONE)
                    {
                        break;
                    }

                    if (result.score <= alpha && alpha > -MATE_SCORE)
                    {
                        beta = (alpha + beta) / 2;
                        alpha = alpha - delta;
                        if (alpha < -MATE_SCORE)
                            alpha = -MATE_SCORE;
                    }
                    else if (result.score >= beta && beta < MATE_SCORE)
                    {
                        beta = beta + delta;
                        if (beta > MATE_SCORE)
                            beta = MATE_SCORE;
                    }
                    else
                    {
                        break;
                    }

                    delta = (int)(delta * (double)asp_growth_factor / 100.0);
                }
            }
            else
            {
                result = search_root(board,
                                     depth,
                                     -MATE_SCORE,
                                     MATE_SCORE,
                                     &search_history,
                                     &stats,
                                     search_context,
                                     &control,
                                     display_currmove ? print_move_info_callback : NULL,
                                     (void *)board,
                                     lichess_draw_rules,
                                     excluded_root_moves,
                                     excluded_root_move_count,
                                     search_moves,
                                     search_move_count);
            }

            if (control.stop || result.move == MOVE_NONE)
            {
                break;
            }

            atomic_store_explicit(&search_context->thread_nodes, stats.nodes, memory_order_relaxed);

            long long elapsed_ms = current_time_ms() - control.start_time_ms;
            if (elapsed_ms < 0)
            {
                elapsed_ms = 0;
            }

            if (options == NULL || !options->silent)
            {
                SearchStats display_stats = stats;
                if (search_context->thread_index == 0)
                {
                    display_stats.nodes += smp_pool_nodes(search_context);
                }
                print_depth_info(depth, multipv_index + 1, &result, &display_stats, elapsed_ms, board);
            }

            if (multipv_index == 0)
            {
                depth_best_result = result;
            }

            if (excluded_root_move_count < 256)
            {
                excluded_root_moves[excluded_root_move_count++] = result.move;
            }

            if (search_should_stop_soft(&control, depth, depth_best_result.move, stats.nodes, search_context))
            {
                break;
            }
        }

        if (control.stop || (stop_signal != NULL && *stop_signal))
        {
            if (best_result.move == MOVE_NONE)
            {
                if (depth_best_result.move != MOVE_NONE)
                {
                    best_result = depth_best_result;
                }
                else if (search_context->root_moves.count > 0 && search_context->root_moves.entries[0].move != MOVE_NONE)
                {
                    best_result.move = search_context->root_moves.entries[0].move;
                    best_result.score = search_context->root_moves.entries[0].score;
                }
            }
            break;
        }

        root_moves_sort(&search_context->root_moves, 0);

        if (search_context->root_moves.count > 0 && search_context->root_moves.entries[0].move != MOVE_NONE && search_context->root_moves.entries[0].score > -MATE_SCORE)
        {
            best_result.score = search_context->root_moves.entries[0].score;
            best_result.move = search_context->root_moves.entries[0].move;
            best_result.pv_length = search_context->root_moves.entries[0].pv_length;
            for (int j = 0; j < search_context->root_moves.entries[0].pv_length && j < MAX_SEARCH_DEPTH; ++j)
            {
                best_result.pv[j] = search_context->root_moves.entries[0].pv[j];
            }
        }
        else if (depth_best_result.move != MOVE_NONE)
        {
            best_result = depth_best_result;
        }

        if (search_should_stop_soft(&control, depth, best_result.move, stats.nodes, search_context))
        {
            break;
        }
    }
    if (search_context->thread_index == 0)
    {
        smp_pool_stop_and_join(search_context);
    }
    // If infinite don't return until stop
    search_wait(&control);

    if (out_nodes != NULL)
    {
        *out_nodes = stats.nodes + (search_context->thread_index == 0 ? smp_pool_nodes(search_context) : 0ULL);
    }

    if (out_result != NULL)
    {
        *out_result = best_result;
    }

    if (local_context && search_context != NULL)
    {
        search_context_destroy(search_context);
    }
    return best_result.move;
}