#include "uci.h"
#include "eval.h"
#include "search.h"
#include "think.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <ctype.h>

static void push_current_position(Board *board, RepetitionHistory *history)
{
    if (history == NULL)
    {
        return;
    }

    repetition_history_init(history);
    repetition_history_push(history, board->hash);
}

static void apply_uci_move(Board *board, RepetitionHistory *history, const char *move_text)
{
    Move move;
    if (!movegen_find_legal_move(board, move_text, &move))
    {
        return;
    }
    Undo undo;
    if (!board_make_move(board, move, &undo))
    {
        return;
    }

    if (history != NULL)
    {
        repetition_history_push(history, board->hash);
    }
}

static void apply_position(Board *board, RepetitionHistory *history, char *line)
{
    char *tokens[2 << 12];
    int token_count = 0;
    for (char *token = strtok(line, " \t\r\n"); token != NULL && token_count < (2 << 12); token = strtok(NULL, " \t\r\n"))
    {
        tokens[token_count++] = token;
    }

    if (token_count < 2)
    {
        return;
    }

    int move_start = 0;
    if (board_set_special(board, tokens[1]))
    {
        push_current_position(board, history);
        move_start = 2;
    }
    else if (strcmp(tokens[1], "fen") == 0)
    {
        int fen_end = 2;
        while (fen_end < token_count && fen_end < 2 + 6 && strcmp(tokens[fen_end], "moves") != 0)
        {
            fen_end++;
        }
        if (fen_end - 2 < 4)
        {
            return;
        }
        char fen[512] = {0};
        int offset = 0;
        for (int i = 2; i < fen_end; ++i)
        {
            offset += snprintf(fen + offset, sizeof(fen) - offset, "%s%s", (i > 2) ? " " : "", tokens[i]);
        }
        if (!board_set_fen(board, fen))
        {
            board_set_special(board, "startpos");
        }
        push_current_position(board, history);
        move_start = fen_end;
    }
    else
    {
        return;
    }

    if (move_start < token_count && strcmp(tokens[move_start], "moves") == 0)
    {
        ++move_start;
    }

    for (int i = move_start; i < token_count; ++i)
    {
        apply_uci_move(board, history, tokens[i]);
    }
}

typedef struct
{
    pthread_t thread;
    bool thread_valid;
    bool searching;
    volatile bool stop_requested;
    volatile bool ignore_limits;
    pthread_mutex_t mutex;
} SearchThreadState;

typedef struct
{
    Board board;
    RepetitionHistory history;
    SearchLimits limits;
    SearchOptions options;
    SearchContext *context;
    volatile bool *stop_requested;
    volatile bool *ignore_limits;
    bool *searching;
    pthread_mutex_t *mutex;
} SearchTask;

static void print_bestmove(Move best, const SearchResult *result, const Board *board, bool ponder_enabled)
{
    if (best == MOVE_NONE)
    {
        printf("bestmove 0000\n");
        fflush(stdout);
        return;
    }

    char buffer[6];
    move_to_string(best, board, buffer);
    printf("bestmove %s", buffer);
    // Output ponder move if ponder is enabled and PV has a second move.
    if (ponder_enabled && result != NULL && result->pv_length >= 2)
    {
        char ponder_buffer[6];
        move_to_string(result->pv[1], board, ponder_buffer);
        printf(" ponder %s", ponder_buffer);
    }
    printf("\n");
    fflush(stdout);
}

static void parse_go_limits(SearchLimits *limits, const char *line, const Board *board)
{
    memset(limits, 0, sizeof(*limits));

    char parse_buffer[4096];
    strncpy(parse_buffer, line, sizeof(parse_buffer) - 1);
    parse_buffer[sizeof(parse_buffer) - 1] = '\0';

    bool parsing_searchmoves = false;

    for (char *token = strtok(parse_buffer, " \t\r\n"); token != NULL; token = strtok(NULL, " \t\r\n"))
    {
        // Only search limited moves at root
        if (strcmp(token, "searchmoves") == 0)
        {
            parsing_searchmoves = true;
            limits->has_search_moves = true;
            continue;
        }

        if (parsing_searchmoves)
        {
            Move m = MOVE_NONE;
            Board temp_board;
            if (board != NULL)
            {
                temp_board = *board;
            }
            if (board != NULL && movegen_find_legal_move(&temp_board, token, &m))
            {
                if (limits->search_move_count < 256)
                {
                    bool duplicate = false;
                    for (int i = 0; i < limits->search_move_count; i++)
                    {
                        if (limits->search_moves[i] == m)
                        {
                            duplicate = true;
                            break;
                        }
                    }
                    if (!duplicate)
                    {
                        limits->search_moves[limits->search_move_count++] = m;
                    }
                }
                continue;
            }
            else
            {
                parsing_searchmoves = false;
            }
        }

        if (strcmp(token, "depth") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                int parsed_depth = atoi(value);
                if (parsed_depth > 0)
                {
                    limits->depth = parsed_depth;
                }
            }
        }
        else if (strcmp(token, "nodes") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                int parsed_nodes = atoi(value);
                if (parsed_nodes > 0) // 0 means no limit
                {
                    limits->nodes = (unsigned long long)parsed_nodes;
                }
            }
        }
        else if (strcmp(token, "movetime") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                limits->movetime_ms = atoi(value);
            }
        }
        else if (strcmp(token, "wtime") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                limits->wtime_ms = atoi(value);
                limits->has_clock_time = true;
            }
        }
        else if (strcmp(token, "btime") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                limits->btime_ms = atoi(value);
                limits->has_clock_time = true;
            }
        }
        else if (strcmp(token, "winc") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                limits->winc_ms = atoi(value);
                limits->has_clock_time = true;
            }
        }
        else if (strcmp(token, "binc") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                limits->binc_ms = atoi(value);
                limits->has_clock_time = true;
            }
        }
        else if (strcmp(token, "movestogo") == 0)
        {
            char *value = strtok(NULL, " \t\r\n");
            if (value != NULL)
            {
                limits->movestogo = atoi(value);
            }
        }
        else if (strcmp(token, "infinite") == 0)
        {
            limits->infinite = true;
        }
        else if (strcmp(token, "ponder") == 0)
        {
            limits->ponder = true;
        }
    }

    if (!limits->has_clock_time && limits->movetime_ms <= 0 && limits->depth <= 0 && limits->nodes == 0 && !limits->ponder)
    {
        limits->infinite = true;
    }
}

static void fnv1a_update(unsigned long long *hash, const void *data, size_t size)
{
    const unsigned char *bytes = (const unsigned char *)data;
    for (size_t i = 0; i < size; ++i)
    {
        *hash = (*hash ^ bytes[i]) * 1099511628211ULL;
    }
}

static void *search_thread_main(void *arg)
{
    SearchTask *task = (SearchTask *)arg;
    SearchResult result = {0};
    Move best = think(&task->board,
                      &task->limits,
                      &task->options,
                      &task->history,
                      task->stop_requested,
                      task->ignore_limits,
                      NULL,
                      &result,
                      task->context);
    print_bestmove(best, &result, &task->board, task->options.ponder);

    pthread_mutex_lock(task->mutex);
    *task->searching = false;
    pthread_mutex_unlock(task->mutex);

    free(task);
    return NULL;
}

static bool search_thread_is_running(SearchThreadState *state)
{
    bool running = false;
    pthread_mutex_lock(&state->mutex);
    running = state->searching;
    pthread_mutex_unlock(&state->mutex);
    return running;
}

static void search_thread_request_stop(SearchThreadState *state)
{
    pthread_mutex_lock(&state->mutex);
    state->stop_requested = true;
    state->ignore_limits = false;
    pthread_mutex_unlock(&state->mutex);
}

static void search_thread_join_if_finished(SearchThreadState *state)
{
    if (!state->thread_valid)
    {
        return;
    }

    if (!search_thread_is_running(state))
    {
        pthread_join(state->thread, NULL);
        state->thread_valid = false;
    }
}

static void search_thread_stop_and_join(SearchThreadState *state)
{
    if (!state->thread_valid)
    {
        return;
    }

    search_thread_request_stop(state);
    pthread_join(state->thread, NULL);
    state->thread_valid = false;
}

static bool search_thread_start(SearchThreadState *state,
                                const Board *board,
                                const RepetitionHistory *history,
                                const SearchLimits *limits,
                                const SearchOptions *options,
                                SearchContext *context)
{
    SearchTask *task = calloc(1, sizeof(*task));
    if (task == NULL)
    {
        return false;
    }

    task->board = *board;
    task->history = *history;
    task->limits = *limits;
    task->options = *options;
    task->context = context;
    task->stop_requested = &state->stop_requested;
    task->ignore_limits = &state->ignore_limits;
    task->searching = &state->searching;
    task->mutex = &state->mutex;

    pthread_mutex_lock(&state->mutex);
    state->stop_requested = false;
    state->ignore_limits = limits->infinite || limits->ponder; // Only stop pondering when receive stop/ponderhit
    state->searching = true;
    pthread_mutex_unlock(&state->mutex);

    if (pthread_create(&state->thread, NULL, search_thread_main, task) != 0)
    {
        pthread_mutex_lock(&state->mutex);
        state->searching = false;
        pthread_mutex_unlock(&state->mutex);
        free(task);
        return false;
    }

    state->thread_valid = true;
    return true;
}

static unsigned long long perft_helper(Board *board, int depth)
{
    if (depth == 0)
    {
        return 1ULL;
    }

    MoveList list;
    generate_pseudo_legal(board, &list);

    if (list.count == 0)
    {
        return 0ULL;
    }

    if (depth == 1)
    {
        unsigned long long nodes = 0;
        for (int i = 0; i < list.count; ++i)
        {
            Undo undo;
            if (board_make_move(board, list.moves[i], &undo))
            {
                nodes++;
                board_unmake_move(board, &undo);
            }
        }
        return nodes;
    }

    unsigned long long nodes = 0;
    for (int i = 0; i < list.count; ++i)
    {
        Undo undo;
        if (board_make_move(board, list.moves[i], &undo))
        {
            nodes += perft_helper(board, depth - 1);
            board_unmake_move(board, &undo);
        }
    }
    return nodes;
}

static void run_perft(Board *board, int depth)
{
    printf("\nRunning performance test to depth %d\n\n", depth);
    fflush(stdout);

    if (depth < 0)
    {
        printf("Total nodes: 0\n");
        printf("Total time: 0ms\n");
        printf("Overall NPS: 0\n\n");
        fflush(stdout);
        return;
    }

    if (depth == 0)
    {
        printf("Total nodes: 1\n");
        printf("Total time: 0ms\n");
        printf("Overall NPS: 0\n\n");
        fflush(stdout);
        return;
    }

    long long start_time = current_time_ms();

    MoveList list;
    generate_pseudo_legal(board, &list);

    unsigned long long total_nodes = 0;
    for (int i = 0; i < list.count; ++i)
    {
        Undo undo;
        if (board_make_move(board, list.moves[i], &undo))
        {
            unsigned long long nodes = perft_helper(board, depth - 1);
            total_nodes += nodes;
            board_unmake_move(board, &undo);

            char move_str[6];
            move_to_string(list.moves[i], board, move_str);
            printf("%s : %llu\n", move_str, nodes);
            fflush(stdout);
        }
    }

    long long total_time = current_time_ms() - start_time;
    if (total_time < 0)
    {
        total_time = 0;
    }

    unsigned long long overall_nps = (total_nodes * 1000ULL) / (total_time > 0 ? total_time : 1);

    printf("\nTotal nodes: %llu\n", total_nodes);
    printf("Total time: %lldms\n", total_time);
    printf("Overall NPS: %llu\n\n", overall_nps);
    fflush(stdout);
}

static int genfens_collect_legal(const Board *board, Move *legal_moves)
{
    MoveList pseudo;
    generate_pseudo_legal(board, &pseudo);
    int count = 0;
    for (int i = 0; i < pseudo.count; ++i)
    {
        if (board_is_move_legal(board, pseudo.moves[i], board->pinned_mask, board->checkers))
        {
            legal_moves[count++] = pseudo.moves[i];
        }
    }
    return count;
}

static void genfens_entry(const char *line, const SearchOptions *options, SearchContext *search_context)
{
    // Parse "genfens <count> seed <n>"
    size_t count = 5;
    unsigned int seed = 5;

    char *endptr = NULL;
    unsigned long long parsed_count = strtoull(line + 7, &endptr, 10);
    if (endptr != line + 7)
    {
        count = (size_t)parsed_count;
    }

    const char *seed_str = strstr(line, "seed");
    if (seed_str != NULL)
    {
        seed = (unsigned int)strtoull(seed_str + 4, NULL, 10);
    }
    if (count == 0)
    {
        return;
    }
    srand(seed);

    // Hash table for deduplicating generated FENs
    size_t table_cap = 16;
    while (table_cap < count * 2)
    {
        table_cap *= 2;
    }

    char (*fens)[128] = malloc(count * sizeof(*fens));
    size_t *table = malloc(table_cap * sizeof(size_t));
    for (size_t i = 0; i < table_cap; ++i)
    {
        table[i] = SIZE_MAX; // empty hash slot
    }

    SearchOptions gen_options = *options;
    gen_options.silent = true;
    gen_options.threads = 1;

    SearchLimits limits = {0};
    limits.depth = 1;

    size_t generated = 0;
    size_t mask = table_cap - 1;

    while (generated < count)
    {
        Board board;
        board_init(&board);

        Move legal_moves[MAX_ORDERED_MOVES];
        bool terminal = false;
        for (int ply = 0; ply < 8; ++ply)
        {
            int legal_count = genfens_collect_legal(&board, legal_moves);
            if (legal_count == 0)
            {
                terminal = true;
                break;
            }
            Undo undo;
            board_make_move(&board, legal_moves[rand() % legal_count], &undo);
        }

        if (terminal || genfens_collect_legal(&board, legal_moves) == 0)
        {
            continue;
        }

        // Check if this FEN has already been generated
        char fen[128];
        board_to_fen(&board, fen, sizeof(fen));

        size_t slot = (size_t)board.hash & mask;
        bool duplicate = false;
        while (table[slot] != SIZE_MAX)
        {
            if (strcmp(fens[table[slot]], fen) == 0)
            {
                duplicate = true;
                break;
            }
            slot = (slot + 1) & mask;
        }
        if (duplicate)
        {
            continue;
        }       

        // Reject positions outside +/- 200 cp
        RepetitionHistory history;
        repetition_history_init(&history);
        repetition_history_push(&history, board.hash);

        unsigned long long nodes = 0;
        volatile bool stop_signal = false;
        SearchResult result = {0};
        think(&board, &limits, &gen_options, &history, &stop_signal, NULL, &nodes, &result, search_context);

        if (abs(result.score) > 2000)
        {
            continue;
        }

        // Store unique FEN and emit progress every 5000 positions
        table[slot] = generated;
        strcpy(fens[generated], fen);
        generated++;

        if (generated % 5000 == 0)
        {
            printf("info gencount %zu\n", generated);
            fflush(stdout);
        }
    }

    // Print all generated FENs at the end
    for (size_t i = 0; i < generated; ++i)
    {
        printf("info string genfens %s\n", fens[i]);
    }
    fflush(stdout);

    free(fens);
    free(table);
}

void uci_loop(int argc, char *argv[])
{
    init_eval();
    init_lmr();
    init_lmp();
    Board board;
    board_init(&board);
    RepetitionHistory history;
    push_current_position(&board, &history);

    SearchOptions options = {0};
    options.overhead_ms = 10;
    options.multipv = 1;
    options.hash_power = 22; // 64 MiB hash
    options.threads = 1;
    options.lichess_draw_rules = false;
    options.display_currmove = false;

    int max_hash = (1 << 30) / 16;

    SearchContext *global_search_context = search_context_create((size_t)options.hash_power, NULL, 0);

    SearchThreadState search_thread = {0};
    pthread_mutex_init(&search_thread.mutex, NULL);

    bool cli_mode = (argc > 1);
    bool cli_done = false;

    char line[4096];
    while (!cli_done)
    {
        if (cli_mode)
        {
            line[0] = '\0';
            for (int i = 1; i < argc; ++i)
            {
                if (i > 1)
                {
                    strncat(line, " ", sizeof(line) - strlen(line) - 1);
                }
                strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
            }
            cli_done = true;
        }
        else
        {
            if (fgets(line, sizeof(line), stdin) == NULL)
            {
                break;
            }
        }

        search_thread_join_if_finished(&search_thread);

        if (strncmp(line, "uci", 3) == 0 && (line[3] == '\0' || line[3] == ' ' || line[3] == '\t' || line[3] == '\r' || line[3] == '\n'))
        {
            printf("id name Cepimetheus\n");
#ifndef ENGINE_VERSION
#define ENGINE_VERSION "NULL"
#endif
            printf("id version %s\n", ENGINE_VERSION);
            printf("id author  George Bland\n");
            printf("option name Overhead type spin default 10 min 0 max 10000\n");
            printf("option name MultiPV type spin default 1 min 1 max 256\n");
            printf("option name Hash type spin default 64 min 0 max %d\n", max_hash);
            printf("option name Threads type spin default 1 min 1 max %d\n", MAX_SEARCH_DEPTH);
            printf("option name Clear Hash type button\n");
            printf("option name Lichess_Draw_Rules type check default false\n");
            printf("option name Display_Currmove type check default false\n");
            printf("option name UCI_Chess960 type check default false\n");
            printf("option name Ponder type check default false\n");
            printf("option name Materialism type spin default 100 min 0 max 199\n");
#ifdef SPSA_TUNING
            // Pruning & reductions
            printf("option name FutilityMargin type spin default %d min 0 max 10000\n", futility_margin);
            printf("option name Futility_MaxDepth type spin default %d min 0 max 10\n", futility_max_depth);
            printf("option name RFP_Margin type spin default %d min 0 max 10000\n", rfp_margin);
            printf("option name RFP_ImprovingMargin type spin default %d min 0 max 10000\n", rfp_improving_margin);
            printf("option name RFP_MaxDepth type spin default %d min 0 max 32\n", rfp_max_depth);
            printf("option name NMP_MinDepth type spin default %d min 0 max 32\n", nmp_min_depth);
            printf("option name NMP_VerificationMinDepth type spin default %d min 0 max 32\n", nmp_verification_min_depth);
            printf("option name NMP_BaseReduction type spin default %d min 0 max 10\n", nmp_base_reduction);
            printf("option name NMP_DepthScale type spin default %d min 0 max 32\n", nmp_depth_scale);
            printf("option name NMP_MinPieces type spin default %d min 0 max 10\n", nmp_min_pieces);
            printf("option name QS_DeltaMargin type spin default %d min 0 max 10000\n", qs_delta_margin);
            printf("option name IIR_MinDepth type spin default %d min 0 max 32\n", iir_min_depth);
            printf("option name IIR_Reduction type spin default %d min 0 max 10\n", iir_reduction);
            printf("option name SE_MinDepth type spin default %d min 0 max 32\n", se_min_depth);
            printf("option name SE_DepthMargin type spin default %d min 0 max 10\n", se_depth_margin);
            printf("option name SE_Margin type spin default %d min 0 max 10000\n", se_margin);
            printf("option name SE_DepthScale type spin default %d min 0 max 10\n", se_depth_scale);
            printf("option name SE_NegativeExtension type spin default %d min 0 max 10\n", se_negative_extension);
            printf("option name Check_Extension type spin default %d min 0 max 10\n", check_extension);
            printf("option name LMR_MinDepth type spin default %d min 0 max 32\n", lmr_min_depth);
            printf("option name LMR_Offset type spin default %d min -1000 max 1000\n", lmr_offset);
            printf("option name LMR_Divisor type spin default %d min 0 max 1000\n", lmr_divisor);
            printf("option name LMR_MoveMultiplier type spin default %d min 0 max 1000\n", lmr_move_multiplier);
            printf("option name LMP_Base type spin default %d min 0 max 1000\n", lmp_base);
            printf("option name LMP_Multiplier type spin default %d min 0 max 1000\n", lmp_multiplier);
            printf("option name LMP_MaxDepth type spin default %d min 0 max 32\n", lmp_max_depth);

            // Move ordering & history
            printf("option name History_BonusCap type spin default %d min 0 max 1000\n", history_bonus_cap);
            printf("option name History_Gravity type spin default %d min 0 max 10000\n", history_gravity);
            printf("option name History_Scale type spin default %d min 0 max 1000\n", history_scale);
            printf("option name Order_KnightPromo type spin default %d min 0 max 10000\n", order_knight_promo);
            printf("option name Order_BishopPromo type spin default %d min 0 max 10000\n", order_bishop_promo);
            printf("option name Order_RookPromo type spin default %d min 0 max 10000\n", order_rook_promo);
            printf("option name Order_QueenPromo type spin default %d min 0 max 10000\n", order_queen_promo);
            printf("option name Order_VictimMult type spin default %d min 0 max 1000\n", order_victim_mult);
            printf("option name Order_Castle type spin default %d min 0 max 10000\n", order_castle);

            // Continuation history
            printf("option name ContHist_BonusCap type spin default %d min 0 max 1000\n", conthist_bonus_cap);
            printf("option name ContHist_1_Gravity type spin default %d min 0 max 10000\n", conthist_1_gravity);
            printf("option name ContHist_1_Scale type spin default %d min 0 max 1000\n", conthist_1_scale);
            printf("option name ContHist_2_Gravity type spin default %d min 0 max 10000\n", conthist_2_gravity);
            printf("option name ContHist_2_Scale type spin default %d min 0 max 1000\n", conthist_2_scale);
            printf("option name ContHist_4_Gravity type spin default %d min 0 max 10000\n", conthist_4_gravity);
            printf("option name ContHist_4_Scale type spin default %d min 0 max 1000\n", conthist_4_scale);

            // Correction history
            printf("option name PawnCorr_Gravity type spin default %d min 0 max 32767\n", pawn_corr_gravity);
            printf("option name PawnCorr_MaxDepth type spin default %d min 0 max 32\n", pawn_corr_max_depth);
            printf("option name PawnCorr_MaxBonus type spin default %d min 0 max 10000\n", pawn_corr_max_bonus);

            // Aspiration window
            printf("option name Asp_MinDepth type spin default %d min 0 max 32\n", asp_min_depth);
            printf("option name Asp_InitialDelta type spin default %d min 0 max 10000\n", asp_initial_delta);
            printf("option name Asp_GrowthFactor type spin default %d min 0 max 1000\n", asp_growth_factor);

            // Time management
            printf("option name Time_SoftDivisor type spin default %d min 0 max 1000\n", time_soft_divisor);
            printf("option name Time_HardDivisor type spin default %d min 0 max 10\n", time_hard_divisor);
            printf("option name Time_ScaleMinDepth type spin default %d min 0 max 32\n", time_scale_min_depth);
            printf("option name Time_NodeScale type spin default %d min 0 max 1000\n", time_node_scale);
#endif
            printf("uciok\n");
            fflush(stdout);
            continue;
        }

        if (strncmp(line, "isready", 7) == 0)
        {
            printf("readyok\n");
            fflush(stdout);
            continue;
        }

        if (strncmp(line, "setoption", 9) == 0)
        {
            for (int i = 9; line[i] != '\0'; i++)
            {
                line[i] = tolower((unsigned char)line[i]);
            }
            char *nametoken = strstr(line, "name");
            char *valuetoken = strstr(line, "value");

            if (nametoken != NULL)
            {
                nametoken += 4;
                while (*nametoken == ' ' || *nametoken == '\t')
                    nametoken++;

                if (strncmp(nametoken, "overhead", 8) == 0 && valuetoken != NULL)
                {
                    valuetoken += 5;
                    while (*valuetoken == ' ' || *valuetoken == '\t')
                        valuetoken++;
                    int parsed_overhead = atoi(valuetoken);
                    if (parsed_overhead >= 0 && parsed_overhead <= 10000)
                    {
                        options.overhead_ms = parsed_overhead;
                    }
                }
                else if (strncmp(nametoken, "multipv", 7) == 0 && valuetoken != NULL)
                {
                    valuetoken += 5;
                    while (*valuetoken == ' ' || *valuetoken == '\t')
                        valuetoken++;
                    int parsed_multipv = atoi(valuetoken);
                    if (parsed_multipv >= 1 && parsed_multipv <= 256)
                    {
                        options.multipv = parsed_multipv;
                    }
                }
                else if (strncmp(nametoken, "clear hash", 10) == 0 || strncmp(nametoken, "clear_hash", 10) == 0)
                {
                    search_thread_stop_and_join(&search_thread);
                    search_context_clear(global_search_context);
                }
                else if (strncmp(nametoken, "hash", 4) == 0 && valuetoken != NULL)
                {
                    valuetoken += 5;
                    while (*valuetoken == ' ' || *valuetoken == '\t')
                        valuetoken++;
                    int parsed_hash = atoi(valuetoken);
                    int new_hash_power = options.hash_power;
                    if (parsed_hash > 0 && parsed_hash <= max_hash)
                    {
                        long long bytes = (long long)parsed_hash << 20;
                        new_hash_power = (int)floor(log2((double)bytes / 16));
                    }
                    else if (parsed_hash == 0)
                    {
                        new_hash_power = 0;
                    }
                    if (new_hash_power != options.hash_power || global_search_context == NULL)
                    {
                        options.hash_power = new_hash_power;
                        search_thread_stop_and_join(&search_thread);
                        search_context_resize(global_search_context, (size_t)options.hash_power);
                    }
                }
                else if (strncmp(nametoken, "threads", 7) == 0 && valuetoken != NULL)
                {
                    valuetoken += 5;
                    while (*valuetoken == ' ' || *valuetoken == '\t')
                        valuetoken++;
                    int thread_count = atoi(valuetoken);
                    if (thread_count >= 1 && thread_count <= MAX_SEARCH_DEPTH)
                    {
                        options.threads = thread_count;
                    }
                }
                else if (strncmp(nametoken, "lichess_draw_rules", 18) == 0)
                {
                    if (valuetoken != NULL)
                    {
                        valuetoken += 5;
                        while (*valuetoken == ' ' || *valuetoken == '\t')
                            valuetoken++;
                        options.lichess_draw_rules = (strncmp(valuetoken, "true", 4) == 0);
                    }
                    else
                    {
                        // No value token means set to true
                        options.lichess_draw_rules = true;
                    }
                }
                else if (strncmp(nametoken, "display_currmove", 16) == 0)
                {
                    if (valuetoken != NULL)
                    {
                        valuetoken += 5;
                        while (*valuetoken == ' ' || *valuetoken == '\t')
                            valuetoken++;
                        options.display_currmove = (strncmp(valuetoken, "true", 4) == 0);
                    }
                    else
                    {
                        options.display_currmove = true;
                    }
                }
                else if (strncmp(nametoken, "uci_chess960", 12) == 0)
                {
                    if (valuetoken != NULL)
                    {
                        valuetoken += 5;
                        while (*valuetoken == ' ' || *valuetoken == '\t')
                            valuetoken++;
                        option_chess960 = (strncmp(valuetoken, "true", 4) == 0);
                    }
                    else
                    {
                        option_chess960 = true;
                    }
                }
                else if (strncmp(nametoken, "ponder", 6) == 0)
                {
                    valuetoken += 5;
                    while (*valuetoken == ' ' || *valuetoken == '\t')
                        valuetoken++;
                    options.ponder = (strncmp(valuetoken, "true", 4) == 0);
                }
                else if (strncmp(nametoken, "materialism", 11) == 0 && valuetoken != NULL)
                {
                    valuetoken += 5;
                    while (*valuetoken == ' ' || *valuetoken == '\t')
                        valuetoken++;
                    int parsed_materialism = atoi(valuetoken);
                    if (parsed_materialism >= 0 && parsed_materialism <= 199)
                    {
                        if (parsed_materialism != get_materialism())
                        {
                            search_thread_stop_and_join(&search_thread);
                            set_materialism(parsed_materialism);
                            search_context_clear(global_search_context);
                        }
                    }
                }
#ifdef SPSA_TUNING
                if (valuetoken != NULL)
                {
                    char *val_ptr = valuetoken + 5;
                    while (*val_ptr == ' ' || *val_ptr == '\t')
                        val_ptr++;
                    int val = atoi(val_ptr);

                    if (strncmp(nametoken, "futilitymargin", 14) == 0)
                        futility_margin = val;
                    else if (strncmp(nametoken, "futility_maxdepth", 17) == 0 || strncmp(nametoken, "futilitymaxdepth", 16) == 0)
                        futility_max_depth = val;
                    else if (strncmp(nametoken, "rfp_improvingmargin", 19) == 0 || strncmp(nametoken, "rfp_improving_margin", 20) == 0 || strncmp(nametoken, "rfp_impmargin", 13) == 0)
                        rfp_improving_margin = val;
                    else if (strncmp(nametoken, "rfp_margin", 10) == 0)
                        rfp_margin = val;
                    else if (strncmp(nametoken, "rfp_maxdepth", 12) == 0)
                        rfp_max_depth = val;
                    else if (strncmp(nametoken, "nmp_mindepth", 12) == 0)
                        nmp_min_depth = val;
                    else if (strncmp(nametoken, "nmp_verificationmindepth", 24) == 0 || strncmp(nametoken, "nmp_verification_mindepth", 25) == 0)
                        nmp_verification_min_depth = val;
                    else if (strncmp(nametoken, "nmp_basereduction", 17) == 0)
                    {
                        nmp_base_reduction = val;
                        nmp_reduction = val;
                    }
                    else if (strncmp(nametoken, "nmp_reduction", 13) == 0)
                    {
                        nmp_base_reduction = val;
                        nmp_reduction = val;
                    }
                    else if (strncmp(nametoken, "nmp_depthscale", 14) == 0)
                        nmp_depth_scale = val;
                    else if (strncmp(nametoken, "nmp_minpieces", 13) == 0)
                        nmp_min_pieces = val;
                    else if (strncmp(nametoken, "qs_deltamargin", 14) == 0)
                        qs_delta_margin = val;
                    else if (strncmp(nametoken, "iir_mindepth", 12) == 0)
                        iir_min_depth = val;
                    else if (strncmp(nametoken, "iir_reduction", 13) == 0)
                        iir_reduction = val;
                    else if (strncmp(nametoken, "se_mindepth", 11) == 0)
                        se_min_depth = val;
                    else if (strncmp(nametoken, "se_depthmargin", 14) == 0)
                        se_depth_margin = val;
                    else if (strncmp(nametoken, "se_margin", 9) == 0)
                        se_margin = val;
                    else if (strncmp(nametoken, "se_depthscale", 13) == 0)
                        se_depth_scale = val;
                    else if (strncmp(nametoken, "se_negativeextension", 20) == 0)
                        se_negative_extension = val;
                    else if (strncmp(nametoken, "check_extension", 15) == 0)
                        check_extension = val;
                    else if (strncmp(nametoken, "lmr_mindepth", 12) == 0)
                        lmr_min_depth = val;
                    else if (strncmp(nametoken, "lmr_offset", 10) == 0)
                    {
                        lmr_offset = val;
                        reinit_lmr();
                    }
                    else if (strncmp(nametoken, "lmr_divisor", 11) == 0)
                    {
                        lmr_divisor = val;
                        reinit_lmr();
                    }
                    else if (strncmp(nametoken, "lmr_movemultiplier", 18) == 0)
                    {
                        lmr_move_multiplier = val;
                        reinit_lmr();
                    }
                    else if (strncmp(nametoken, "lmp_base", 8) == 0)
                    {
                        lmp_base = val;
                        reinit_lmp();
                    }
                    else if (strncmp(nametoken, "lmp_multiplier", 14) == 0)
                    {
                        lmp_multiplier = val;
                        reinit_lmp();
                    }
                    else if (strncmp(nametoken, "lmp_maxdepth", 12) == 0)
                        lmp_max_depth = val;
                    else if (strncmp(nametoken, "history_bonuscap", 16) == 0)
                        history_bonus_cap = val;
                    else if (strncmp(nametoken, "history_gravity", 15) == 0)
                        history_gravity = val;
                    else if (strncmp(nametoken, "history_scale", 13) == 0)
                        history_scale = val;
                    else if (strncmp(nametoken, "order_knightpromo", 17) == 0)
                        order_knight_promo = val;
                    else if (strncmp(nametoken, "order_bishoppromo", 17) == 0)
                        order_bishop_promo = val;
                    else if (strncmp(nametoken, "order_rookpromo", 15) == 0)
                        order_rook_promo = val;
                    else if (strncmp(nametoken, "order_queenpromo", 16) == 0)
                        order_queen_promo = val;
                    else if (strncmp(nametoken, "order_victimmult", 16) == 0)
                        order_victim_mult = val;
                    else if (strncmp(nametoken, "order_castle", 12) == 0)
                        order_castle = val;
                    else if (strncmp(nametoken, "conthist_bonuscap", 17) == 0)
                        conthist_bonus_cap = val;
                    else if (strncmp(nametoken, "conthist_1_gravity", 18) == 0)
                        conthist_1_gravity = val;
                    else if (strncmp(nametoken, "conthist_1_scale", 16) == 0)
                        conthist_1_scale = val;
                    else if (strncmp(nametoken, "conthist_2_gravity", 18) == 0)
                        conthist_2_gravity = val;
                    else if (strncmp(nametoken, "conthist_2_scale", 16) == 0)
                        conthist_2_scale = val;
                    else if (strncmp(nametoken, "conthist_4_gravity", 18) == 0)
                        conthist_4_gravity = val;
                    else if (strncmp(nametoken, "conthist_4_scale", 16) == 0)
                        conthist_4_scale = val;
                    else if (strncmp(nametoken, "pawncorr_gravity", 16) == 0)
                        pawn_corr_gravity = val;
                    else if (strncmp(nametoken, "pawncorr_maxdepth", 17) == 0)
                        pawn_corr_max_depth = val;
                    else if (strncmp(nametoken, "pawncorr_maxbonus", 17) == 0)
                        pawn_corr_max_bonus = val;
                    else if (strncmp(nametoken, "asp_mindepth", 12) == 0)
                        asp_min_depth = val;
                    else if (strncmp(nametoken, "asp_initialdelta", 16) == 0)
                        asp_initial_delta = val;
                    else if (strncmp(nametoken, "asp_growthfactor", 16) == 0)
                        asp_growth_factor = val;
                    else if (strncmp(nametoken, "time_softdivisor", 16) == 0)
                        time_soft_divisor = val;
                    else if (strncmp(nametoken, "time_harddivisor", 16) == 0)
                        time_hard_divisor = val;
                    else if (strncmp(nametoken, "time_scalemindepth", 18) == 0)
                        time_scale_min_depth = val;
                    else if (strncmp(nametoken, "time_nodescale", 14) == 0)
                        time_node_scale = val;
                }
#endif
            }
            continue;
        }

        if (strncmp(line, "ucinewgame", 10) == 0)
        {
            search_thread_stop_and_join(&search_thread);
            board_set_special(&board, "startpos");
            push_current_position(&board, &history);
            search_context_clear(global_search_context);
            continue;
        }

        if (strncmp(line, "position", 8) == 0)
        {
            search_thread_stop_and_join(&search_thread);
            apply_position(&board, &history, line);
            continue;
        }

        if (strncmp(line, "eval", 4) == 0 && (line[4] == '\0' || line[4] == ' ' || line[4] == '\t' || line[4] == '\r' || line[4] == '\n'))
        {
            search_thread_stop_and_join(&search_thread);
            int score = evaluate_position(&board);
            printf("%d\n", score);
            fflush(stdout);
            continue;
        }

        if (strncmp(line, "genfens", 7) == 0 && (line[7] == '\0' || line[7] == ' ' || line[7] == '\t' || line[7] == '\r' || line[7] == '\n'))
        {
            search_thread_stop_and_join(&search_thread);
            genfens_entry(line, &options, global_search_context);
            continue;
        }

        if (strncmp(line, "bench", 5) == 0 && (line[5] == '\0' || line[5] == ' ' || line[5] == '\t' || line[5] == '\r' || line[5] == '\n'))
        {
            search_thread_stop_and_join(&search_thread);

            int target_depth = 12;
            char *depth_token = strstr(line, "depth");
            if (depth_token != NULL)
            {
                depth_token += 5;
                while (*depth_token == ' ' || *depth_token == '\t')
                    depth_token++;
                int parsed_depth = atoi(depth_token);
                if (parsed_depth > 0)
                {
                    target_depth = parsed_depth;
                }
            }
            else
            {
                char *p = line + 5;
                while (*p == ' ' || *p == '\t')
                    p++;
                if (*p >= '0' && *p <= '9')
                {
                    int parsed_depth = atoi(p);
                    if (parsed_depth > 0)
                    {
                        target_depth = parsed_depth;
                    }
                }
            }

            typedef struct
            {
                const char *name;
                const char *fen;
            } BenchPosition;

            const BenchPosition bench_positions[] = {
                {"pos0", "rnbqkbnr/pppppppp/8/8/8/8/PPPPPPPP/RNBQKBNR w KQkq - 0 1"},
                {"pos3", "rnbqkb1r/pppppppp/5n2/8/P7/5N2/1PPPPPPP/RNBQKB1R b KQkq - 0 2"},
                {"pos6", "rn1qkb1r/ppp1pppp/3p1n2/5b2/P7/R4N2/1PPPPPPP/1NBQKB1R w Kkq - 2 4"},
                {"pos9", "r2qkb1r/ppp1pppp/n2p1n2/5b2/P2N4/R3P3/1PPP1PPP/1NBQKB1R b Kkq - 2 5"},
                {"pos12", "r2qkb1r/p1pbpppp/p2p1n2/8/P2N4/R3P3/1PPP1PPP/1NBQK2R w Kkq - 0 7"},
                {"pos15", "r2qkb1r/p1pb1ppp/p2p1n2/4p3/P7/R3PN2/1PPPQPPP/1NB1K2R b Kkq - 1 8"},
                {"pos18", "r2qkb1r/p2b1ppp/p2p1n2/2p5/P2Np3/R3P3/1PPPQPPP/1NB1K2R w Kkq - 0 10"},
                {"pos21", "r2qkb1r/p2b1ppp/p4n2/2pp4/P1P1p3/RN2P3/1P1PQPPP/1NB1K2R b Kkq - 0 11"},
                {"pos24", "r2qkb1r/p2b1ppp/p4n2/2p5/P1Pp4/RN1pP3/1P2QPPP/1NB1K2R w Kkq - 0 13"},
                {"pos27", "r2qkb1r/p4ppp/p1b2n2/2p5/P1Pp4/RN1QPP2/1P4PP/1NB1K2R b Kkq - 0 14"},
                {"pos30", "r3k2r/p2q1ppp/p1bb1n2/2p5/P1Pp4/RN1QPP2/1P4PP/1NB2RK1 w kq - 3 16"},
                {"pos33", "r3k2r/p2q1ppp/p1bb1n2/8/P1Pp4/RN1Q1P2/1P4PP/1NB1R1K1 b kq - 1 17"},
                {"pos36", "r4k1r/p2qbppp/p1b2n2/2P5/P2p4/RN1Q1P2/1P4PP/1NB1R1K1 w - - 1 19"},
                {"pos39", "r4k1r/p2qbppp/Q1b2n2/2P5/P4B2/RN1p1P2/1P4PP/1N2R1K1 b - - 1 20"},
                {"pos42", "r4k1r/p2qb1pp/Q1b2p2/2P1B2n/P7/RN1p1P2/1P4PP/1N2R1K1 w - - 0 22"},
                {"pos45", "r4k1r/p2qb1pp/Q1b2p2/2P5/P2B1n2/RN1p1P2/1P4PP/1N2R2K b - - 3 23"},
                {"pos48", "r4k1r/p3b1pp/Q4p2/2P5/P2B1nq1/RN1p1b2/1P4PP/1N2R1K1 w - - 2 25"},
                {"pos51", "r4k1r/p3b1pp/Q4p2/2P5/P2B2q1/RN1p1bPn/1P5P/1N2RK2 b - - 2 26"},
                {"pos54", "r4k1r/p3b1pp/Q4p2/2P5/P2Bq3/RN1p2Pn/1P5P/1N3K2 w - - 0 28"},
                {"pos57", "r4k1r/p3b1pp/5p2/2P5/P2B4/RN1q2Pn/1P4KP/1N6 b - - 1 29"},
                {"pos60", "r4k1r/p3b1pp/5p2/2P5/P7/RN4Pn/1P3qKP/1N6 w - - 0 31"},
                {"pos63", "r4k1r/p3b1pp/5p2/2P5/P6K/RN4P1/1P5P/1N3q2 b - - 2 32"},
                {"pos66", "r4k1r/p3b1pp/8/2P2p1K/P7/RN4Pq/1P5P/1N6 w - - 2 34"}};

            size_t num_positions = sizeof(bench_positions) / sizeof(bench_positions[0]);
            printf("Searching %zu positions at depth %d...\n", num_positions, target_depth);
            fflush(stdout);

            unsigned long long total_nodes = 0;
            unsigned long long bench_hash = 14695981039346656037ULL;
            long long start_time = current_time_ms();

            SearchOptions bench_options = options;
            bench_options.silent = true;

            for (size_t i = 0; i < num_positions; ++i)
            {
                Board bench_board;
                board_init(&bench_board);
                if (!board_set_fen(&bench_board, bench_positions[i].fen))
                {
                    printf("Error: Invalid FEN %s\n", bench_positions[i].fen);
                    continue;
                }

                RepetitionHistory bench_history;
                repetition_history_init(&bench_history);
                repetition_history_push(&bench_history, bench_board.hash);

                SearchLimits limits = {0};
                limits.depth = target_depth;

                unsigned long long nodes = 0;
                volatile bool stop_signal = false;
                SearchResult result = {0};

                search_context_clear(global_search_context);
                think(&bench_board, &limits, &bench_options, &bench_history, &stop_signal, NULL, &nodes, &result, global_search_context);

                // Update benchmark hash with search result fields to verify correctness across edits
                fnv1a_update(&bench_hash, &result.score, sizeof(result.score));
                fnv1a_update(&bench_hash, &result.move, sizeof(result.move));
                fnv1a_update(&bench_hash, &result.pv_length, sizeof(result.pv_length));
                for (int j = 0; j < result.pv_length; ++j)
                {
                    fnv1a_update(&bench_hash, &result.pv[j], sizeof(result.pv[j]));
                }

                total_nodes += nodes;
            }

            long long total_time = current_time_ms() - start_time;
            if (total_time < 0)
            {
                total_time = 0;
            }

            unsigned long long overall_nps = (total_nodes * 1000ULL) / (total_time > 0 ? total_time : 1);
            printf("nodes %llu nps %llu ms %lld hash 0x%016llx\n", total_nodes, overall_nps, total_time, bench_hash);
            fflush(stdout);
            continue;
        }

        if (strncmp(line, "go", 2) == 0 && (line[2] == '\0' || line[2] == ' ' || line[2] == '\t' || line[2] == '\r' || line[2] == '\n'))
        {
            search_thread_stop_and_join(&search_thread);

            char *perft_token = strstr(line, "perft");
            if (perft_token != NULL)
            {
                perft_token += 5;
                while (*perft_token == ' ' || *perft_token == '\t')
                {
                    perft_token++;
                }
                int depth = atoi(perft_token);
                Board temp_board = board;
                run_perft(&temp_board, depth);
                continue;
            }

            SearchLimits limits;
            parse_go_limits(&limits, line, &board);
            if (!search_thread_start(&search_thread, &board, &history, &limits, &options, global_search_context))
            {
                print_bestmove(MOVE_NONE, NULL, &board, false);
            }
            continue;
        }

        if (strncmp(line, "ponderhit", 9) == 0)
        {
            // Ponder search is now subject to time controls
            // Has the potential to immediately return
            pthread_mutex_lock(&search_thread.mutex);
            search_thread.ignore_limits = false;
            pthread_mutex_unlock(&search_thread.mutex);
            continue;
        }

        if (strncmp(line, "stop", 4) == 0)
        {
            search_thread_stop_and_join(&search_thread);
            continue;
        }

        if (strncmp(line, "quit", 4) == 0)
        {
            search_thread_stop_and_join(&search_thread);
            break;
        }
    }

    search_thread_stop_and_join(&search_thread);
    search_thread_join_if_finished(&search_thread);
    pthread_mutex_destroy(&search_thread.mutex);
    search_context_destroy(global_search_context);
}
