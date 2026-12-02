#include "search.h"
#include "search_helpers.h"

#include "eval.h"
#include "movegen.h"
#include "movepicker.h"
#include "zobrist.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static int quiescence(Board *board,
                      int alpha,
                      int beta,
                      RepetitionHistory *history,
                      SearchStats *stats,
                      SearchStack *ss,
                      int qply,
                      SearchContext *context,
                      SearchControl *control,
                      bool lichess_draw_rules)
{
    int ply = ss->ply;
    ++stats->nodes;
    if (ply > stats->seldepth)
    {
        stats->seldepth = ply;
    }

    if (board->king_square[board->side] < 0)
    {
        return -MATE_SCORE + ply;
    }

    if (board_is_draw(board, history, ply, lichess_draw_rules))
    {
        return 0;
    }

    bool in_check = board_is_in_check(board, board->side);
    Move best_move = MOVE_NONE;
    int stand_pat = -MATE_SCORE + ply;
    int raw_eval = EVAL_NONE;

    if (in_check)
    {
        ss->static_eval = EVAL_NONE;
    }
    else
    {
        raw_eval = evaluate_position(board);
        stand_pat = raw_eval + pawn_corr_score(context, board);
        if (stand_pat >= MATE_SCORE - MAX_PLY_DEPTH)
            stand_pat = MATE_SCORE - MAX_PLY_DEPTH - 1;
        else if (stand_pat <= -MATE_SCORE + MAX_PLY_DEPTH)
            stand_pat = -MATE_SCORE + MAX_PLY_DEPTH + 1;
        ss->static_eval = stand_pat;

        if (stand_pat >= beta)
        {
            return beta;
        }

        if (stand_pat > alpha)
        {
            alpha = stand_pat;
        }
    }

    MovePicker picker;
    // Pass NULL as context to disable killer move sorting in qsearch
    movepicker_init(&picker, board, NULL, ss, MOVE_NONE, NULL, 0, true);

    bool has_legal_move = false;
    Move move;

    while ((move = movepicker_next_move(&picker)) != MOVE_NONE)
    {
        if (search_should_stop(control, stats->nodes))
        {
            break;
        }

        // Delta Pruning
        if (!in_check)
        {
            int captured_val = get_captured_piece_value(board, move);
            int gain = captured_val;
            if (move_is_promotion(move))
            {
                gain += piece_values[move_promotion_piece_type(move)] - 1000;
            }

            if (stand_pat + gain + qs_delta_margin < alpha)
            {
                continue;
            }
        }

        Undo undo;

        int move_piece = board_piece_at(board, move_from(move));
        if (!board_make_move(board, move, &undo))
        {
            continue;
        }

        has_legal_move = true;

        int score;
        if (board->king_square[board->side] < 0)
        {
            score = MATE_SCORE - (ply + 1);
        }
        else if (board_is_in_check(board, board->side ^ 1))
        {
            score = -MATE_SCORE + (ply + 1);
        }
        else
        {
            if (!repetition_history_push(history, board->hash))
            {
                board_unmake_move(board, &undo);
                continue;
            }

            (ss + 1)->ply = ss->ply + 1;
            (ss + 1)->move = move;
            (ss + 1)->static_eval = EVAL_NONE;
            (ss + 1)->excluded_move = MOVE_NONE;
            (ss + 1)->cont_entry = (context != NULL && move_piece >= 0 && move_piece < PIECE_NB) ? &context->cont_hist[move_piece][move_to(move)] : NULL;

            score = -quiescence(board, -beta, -alpha, history, stats, ss + 1, qply + 1, context, control, lichess_draw_rules);
            --history->count;
        }

        if (best_move == MOVE_NONE || score > alpha)
        {
            best_move = move;
        }

        board_unmake_move(board, &undo);

        if (score >= beta)
        {
            return beta;
        }

        if (score > alpha)
        {
            alpha = score;
        }
    }

    if (!has_legal_move)
    {
        if (!in_check && board_has_any_legal_move(board))
        {
            return alpha;
        }

        EvalTerminalState terminal_state = eval_terminal_state(board, false);
        if (terminal_state != EVAL_TERMINAL_NONE)
        {
            return eval_terminal_score(terminal_state, ply);
        }
    }

    if (context != NULL && context->table != NULL && !control->stop)
    {
        TranspositionScoreType score_type = transposition_score_type(alpha, alpha, beta);
        transposition_table_store(context->table, board->hash, 0, alpha, score_type, best_move, in_check ? EVAL_NONE : raw_eval, ply);
    }

    return alpha;
}

// Alpha-beta pruned negamax search.
static SearchResult negamax(Board *board,
                            int depth,
                            int alpha,
                            int beta,
                            RepetitionHistory *history,
                            SearchStats *stats,
                            SearchStack *ss,
                            SearchContext *context,
                            SearchControl *control,
                            bool lichess_draw_rules)
{
    int ply = ss->ply;
    SearchResult result = {0, MOVE_NONE, {0}, 0};
    // Original bounds to determine cutoff types
    const int alpha_orig = alpha;
    const int beta_orig = beta;

    // Determine PV node implicitly by checking if the search window width is greater than 1.
    const bool pv_node = (beta - alpha) > 1;

    // Time constraint met
    if (search_should_stop(control, stats->nodes))
    {
        result.score = alpha;
        return result;
    }

    ++stats->nodes;
    if (ply > stats->seldepth)
    {
        stats->seldepth = ply;
    }

    if (board->king_square[board->side] < 0)
    {
        result.score = -MATE_SCORE + ply;
        return result;
    }

    if (board_is_draw(board, history, ply, lichess_draw_rules))
    {
        result.score = 0;
        return result;
    }

    Move tt_move = MOVE_NONE;
    int tt_score = 0;
    int tt_depth = -1;
    TranspositionScoreType tt_bound = TT_SCORE_UPPER;
    TranspositionEntry entry = {0};
    bool tt_hit = false;
    if (context != NULL && context->table != NULL)
    {
        entry = transposition_table_lookup(context->table, board->hash);
        tt_hit = (entry.hash != 0);
        bool tt_cutoff = false;

        if (tt_hit)
        {
            tt_move = entry.best_move;
            tt_score = score_from_tt(entry.score, ply);
            tt_depth = entry.depth;
            tt_bound = tt_entry_bound(&entry);

            if (ss->excluded_move == MOVE_NONE && tt_depth >= depth)
            {
                TranspositionScoreType score_type = tt_bound;
                // (Using TT in PV can cause the info PV to be truncated but this is neccessary to maximise search speed)
                if (pv_node)
                {
                    // On PV nodes, only allow EXACT cutoffs
                    // Bound scores from null-window searches would return imprecise values and corrupt the PV.
                    if (score_type == TT_SCORE_EXACT)
                    {
                        tt_cutoff = true;
                    }
                }
                else
                {
                    // On non-PV nodes, allow all TT cutoffs (EXACT, LOWER, UPPER).
                    if (score_type == TT_SCORE_EXACT)
                    {
                        tt_cutoff = true;
                    }
                    else if (score_type == TT_SCORE_LOWER && tt_score >= beta)
                    {
                        tt_cutoff = true;
                    }
                    else if (score_type == TT_SCORE_UPPER && tt_score <= alpha)
                    {
                        tt_cutoff = true;
                    }
                }
            }
        }

        bool is_repeated = false;
        // Check if the current position is a repeated position in the real game history
        if (tt_cutoff && history != NULL && history->count > 1)
        {
            U64 current_key = board->hash;
            int start = 0;
            int history_limit = history->count - 1;
            int halfmove_limit = history->count - 1 - board->halfmove_clock;
            if (halfmove_limit > start)
            {
                start = halfmove_limit;
            }
            for (int i = start; i < history_limit; ++i)
            {
                if (history->keys[i] == current_key)
                {
                    is_repeated = true;
                    break;
                }
            }
        }
        if (tt_cutoff && !is_repeated)
        {
            result.score = tt_score;

            int pv_depth = 0;
            Undo undos[MAX_SEARCH_DEPTH];
            U64 pv_hashes[MAX_SEARCH_DEPTH];
            // Build a temporary history that includes the current path so that
            // board_is_draw() can detect threefold repetitions inside the PV.
            RepetitionHistory pv_history = *history;
            while (pv_depth < depth && result.pv_length < MAX_SEARCH_DEPTH)
            {
                U64 hash = board->hash;

                // Stop if the current position is already a draw.
                if (board_is_draw(board, &pv_history, ply + pv_depth, lichess_draw_rules))
                {
                    break;
                }

                // Avoid infinite loops if there is a cycle in the TT
                bool cycle = false;
                for (int h = 0; h < pv_depth; ++h)
                {
                    if (pv_hashes[h] == hash)
                    {
                        cycle = true;
                        break;
                    }
                }
                if (cycle)
                {
                    break;
                }

                pv_hashes[pv_depth] = hash;
                TranspositionEntry pv_entry = (pv_depth == 0) ? entry : transposition_table_lookup(context->table, hash);
                if (pv_entry.hash == 0 || pv_entry.best_move == MOVE_NONE)
                {
                    break;
                }

                if (!is_move_pseudo_legal(board, pv_entry.best_move))
                {
                    break;
                }

                if (!board_make_move(board, pv_entry.best_move, &undos[pv_depth]))
                {
                    break;
                }

                // Record the new position in the temporary history so that subsequent iterations can detect draws through it.
                U64 new_hash = board->hash;
                if (!repetition_history_push(&pv_history, new_hash))
                {
                    // History full
                    board_unmake_move(board, &undos[pv_depth]);
                    break;
                }

                result.pv[result.pv_length++] = pv_entry.best_move;
                pv_depth++;
            }
            // Now unmake all the moves we made
            for (int j = pv_depth - 1; j >= 0; --j)
            {
                board_unmake_move(board, &undos[j]);
            }

            if (result.pv_length > 0)
            {
                result.move = result.pv[0];
            }

            return result;
        }
    }

    // At leaf node, quiescence search
    if (depth <= 0)
    {
        result.score = quiescence(board, alpha, beta, history, stats, ss, 0, context, control, lichess_draw_rules);
        return result;
    }

    Move previous_move = (ss - 1)->move;

    // Null-move pruning
    if (!pv_node &&                                             // Disallowed in PV nodes- PV must be a legal continuation
        previous_move != MOVE_NONE &&                           // Disallow null move immediately after a null move
        ss->excluded_move == MOVE_NONE &&                       // Disallowed in singular verification search
        (context == NULL || ss->ply >= context->nmp_min_ply) && // Disallowed during NMP verification search
        depth >= nmp_min_depth &&                               // NMP not done near leaves as tree is already small, and NMP has overhead
        beta < MATE_SCORE - MAX_PLY_DEPTH &&                    // Not done in mating sequences
        !board_is_in_check(board, board->side) &&               // In check passing is illegal
        has_sufficient_nmp_material(board))                     // Not done in endgames to avoid zugzwang issues
    {
        int scale = nmp_depth_scale > 0 ? nmp_depth_scale : 1;
        int reduction = nmp_base_reduction + depth / scale;
        int child_depth = depth - 1 - reduction;
        if (child_depth < 0)
            child_depth = 0;

        // Test if we fail high even if we skip a move
        Undo undo;
        board_make_null_move(board, &undo);
        (ss + 1)->ply = ss->ply + 1;
        (ss + 1)->move = MOVE_NONE;
        (ss + 1)->static_eval = EVAL_NONE;
        (ss + 1)->excluded_move = MOVE_NONE;
        (ss + 1)->cont_entry = NULL;
        SearchResult null_child = negamax(board,
                                          child_depth,
                                          -beta,
                                          -beta + 1,
                                          history,
                                          stats,
                                          ss + 1,
                                          context,
                                          control,
                                          lichess_draw_rules);
        int null_score = -null_child.score;
        board_unmake_move(board, &undo);

        // Null search failed high
        // Position is very good or zugzwang
        if (null_score >= beta)
        {
            // Skip verification when at low depth or if already in a verification search
            if (depth < nmp_verification_min_depth || (context != NULL && context->nmp_min_ply > 0))
            {
                // We assume not zugzwang to save time at low depths
                result.score = beta;
                return result;
            }

            // When sufficient depth perform a verification search (in case position was zugzwang)
            // I tried limiting this to when we have few pieces but surprisingly this didn't gain
            if (context != NULL)
            {
                // Disable NMP for 3/4 of the verification search depth
                int nmp_verif_suppress = 3 * child_depth / 4;
                if (nmp_verif_suppress < 1)
                    nmp_verif_suppress = 1;
                context->nmp_min_ply = ss->ply + nmp_verif_suppress;

                SearchResult verif = negamax(board,
                                             child_depth, // Verification search at same depth as null search, could experiment with unlinking these?
                                             beta - 1,
                                             beta,
                                             history,
                                             stats,
                                             ss,
                                             context,
                                             control,
                                             lichess_draw_rules);

                context->nmp_min_ply = 0;

                if (control->stop)
                {
                    result.score = alpha;
                    return result;
                }

                if (verif.score >= beta)
                {
                    // Verification passed: not zugzwang, safe to prune
                    result.score = beta;
                    return result;
                }
            }
            else
            {
                result.score = beta;
                return result;
            }
        }
    }

    bool in_check = board_is_in_check(board, board->side);
    bool futility_prune = false;
    bool improving = false;
    int raw_eval = EVAL_NONE;
    if (in_check)
    {
        depth += check_extension; // Check extension to ensure forcing lines are fully explored
        ss->static_eval = EVAL_NONE;
    }
    else // The following pruning doesn't occur when in check so we can reuse this is_in_check to save compute
    {
        if (tt_hit && entry.static_eval != EVAL_NONE)
        {
            raw_eval = entry.static_eval; // Cached static eval
        }
        else
        {
            raw_eval = evaluate_position(board);
        }
        int static_eval = raw_eval + pawn_corr_score(context, board);
        if (static_eval >= MATE_SCORE - MAX_PLY_DEPTH)
            static_eval = MATE_SCORE - MAX_PLY_DEPTH - 1;
        else if (static_eval <= -MATE_SCORE + MAX_PLY_DEPTH)
            static_eval = -MATE_SCORE + MAX_PLY_DEPTH + 1;
        ss->static_eval = static_eval;

        improving = !in_check && ply > 1 && (ss - 2)->static_eval != EVAL_NONE && ss->static_eval > (ss - 2)->static_eval;

        int eval = static_eval;
        // Improve eval estimation based on TT score and bounds
        if (tt_hit && abs(tt_score) < MATE_SCORE - MAX_PLY_DEPTH)
        {
            if (tt_bound == TT_SCORE_EXACT || (tt_bound == TT_SCORE_LOWER && tt_score > eval) || (tt_bound == TT_SCORE_UPPER && tt_score < eval))
            {
                eval = tt_score;
            }
        }

        // Reverse Futility Pruning: At relatively shallow non-PV nodes, if the static eval exceeds beta by a depth-dependent margin, prune the entire node (the position is so good it's already winning)
        int rfp_margin_val = (improving ? rfp_improving_margin : rfp_margin) * depth;
        if (!pv_node && depth <= rfp_max_depth && abs(eval) < MATE_SCORE - MAX_PLY_DEPTH // Don't prune in mating sequences
            && eval - rfp_margin_val > beta)
        {
            result.score = eval;
            return result;
        }
        // Futility Pruning: At shallow depths, if static evaluation plus a safety margin is still less than alpha, prune all remaining quiet moves (a quiet move cannot save eval)
        if (depth <= futility_max_depth && abs(alpha) < MATE_SCORE - MAX_PLY_DEPTH && eval + futility_margin * depth < alpha)
        {
            futility_prune = true;
        }
    }

    // Internal Iterative Reductions, if no TT move then move ordering will be worse so reduce depth to save time
    if (context != NULL && !tt_hit && depth >= iir_min_depth && !pv_node)
    {
        depth -= iir_reduction;
        if (depth < 0)
            depth = 0;
    }

    // Singular Extension: If a TT move exists and is significantly better than all alternative moves, extend its search depth by 1 to explore it deeper.
    int extension = 0;
    if (ss->excluded_move == MOVE_NONE                                                  // Prevent an infinite loop
        && depth > se_min_depth                                                         // Don't extend near leaves
        && tt_move != MOVE_NONE && tt_hit && tt_depth >= depth - se_depth_margin // Only use good TT moves
        && tt_bound != TT_SCORE_UPPER && abs(tt_score) < MATE_SCORE - MAX_PLY_DEPTH)
    {
        // If all other moves are below beta_target then node is considered singular
        int beta_target = tt_score - se_margin * depth;
        if (beta_target < -MATE_SCORE + MAX_PLY_DEPTH)
        {
            beta_target = -MATE_SCORE + MAX_PLY_DEPTH;
        }

        // Perform singular verification search at reduced depth
        int se_scale = se_depth_scale > 0 ? se_depth_scale : 1;
        int se_depth = (depth - 1) / se_scale;

        ss->excluded_move = tt_move;
        SearchResult se_child = negamax(board,
                                        se_depth,
                                        beta_target - 1,
                                        beta_target,
                                        history,
                                        stats,
                                        ss,
                                        context,
                                        control,
                                        lichess_draw_rules);
        ss->excluded_move = MOVE_NONE;

        if (se_child.score < beta_target)
        {
            extension = 1;
        }
        else if (beta_target >= beta) // Not Singular
        {
            // SE Multicut: if another move beats beta_target at reduced depth and beta_target >= beta then
            // multiple moves failed high, therefore TT move is not special so we can prune this subtree immediately.
            result.score = beta_target;
            return result;
        }
        else if (tt_score >= beta) // Expected fail high so negative extension
        {
            extension = -se_negative_extension;
        }
    }

    MovePicker picker;
    movepicker_init(&picker, board, context, ss, tt_move, (ss->excluded_move != MOVE_NONE) ? &ss->excluded_move : NULL, (ss->excluded_move != MOVE_NONE) ? 1 : 0, false);

    bool has_legal_move = false;
    Move quiet_searched[MAX_QUIET_TRACKED];
    int quiet_searched_count = 0;
    int legal_moves_searched = 0;

    Move move;

    // Main move loop
    while ((move = movepicker_next_move(&picker)) != MOVE_NONE)
    {
        if (search_should_stop(control, stats->nodes))
        {
            break;
        }

        if (move == ss->excluded_move)
        {
            continue;
        }

        bool is_quiet = move_is_quiet(move);

        if (futility_prune && is_quiet && !move_ischeck(board, move))
        {
            continue;
        }

        // Late Move Pruning (LMP) - Quiet only pruning when remaining depth <= lmp_max_depth
        if (depth <= lmp_max_depth && depth < 33 && !in_check && is_quiet && !pv_node)
        {
            // When not improving, halve the number of quiet moves retained
            int limit = improving ? lmp_quiet_limits[depth] : (lmp_quiet_limits[depth] >> 1);
            if (quiet_searched_count >= limit)
            {
                continue;
            }
        }

        Undo undo;
        int move_piece = board_piece_at(board, move_from(move));

        if (!board_make_move(board, move, &undo))
        {
            continue; // Illegal move, skip
        }

        has_legal_move = true;

        // Track searched quiet moves for history malus on cutoff.
        if (is_quiet && quiet_searched_count < MAX_QUIET_TRACKED)
        {
            quiet_searched[quiet_searched_count++] = move;
        }

        U64 key = board->hash;
        if (!repetition_history_push(history, key))
        {
            board_unmake_move(board, &undo);
            continue;
        }

        (ss + 1)->ply = ss->ply + 1;
        (ss + 1)->move = move;
        (ss + 1)->static_eval = EVAL_NONE;
        (ss + 1)->excluded_move = MOVE_NONE;
        (ss + 1)->cont_entry = (context != NULL && move_piece >= 0 && move_piece < PIECE_NB) ? &context->cont_hist[move_piece][move_to(move)] : NULL;

        int ext = (move == tt_move) ? extension : 0;
        SearchResult child;
        if (legal_moves_searched == 0)
        {
            // First move is searched with the full window (plus extension if singular)
            child = negamax(board, depth - 1 + ext, -beta, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
        }
        else
        {
            // Subsequent moves use a null window
            // Late Move Reductions (LMR)
            int r = 0;
            if (depth >= lmr_min_depth && is_quiet)
            {
                int d = depth > 63 ? 63 : depth;
                int m = legal_moves_searched > 255 ? 255 : legal_moves_searched;
                r = LMR[d][m];
            }

            if (r > 0)
            {
                if (!improving)
                {
                    r++;
                }
                child = negamax(board, depth - 1 - r, -alpha - 1, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
                if (control->stop)
                {
                    --history->count;
                    board_unmake_move(board, &undo);
                    break;
                }
                int score = -child.score;
                if (score > alpha) // If it fails high do a full search
                {
                    child = negamax(board, depth - 1, -alpha - 1, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
                }
            }
            else
            {
                child = negamax(board, depth - 1, -alpha - 1, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
            }

            if (control->stop)
            {
                --history->count;
                board_unmake_move(board, &undo);
                break;
            }

            int score = -child.score;

            // If the null-window search fails high, we must re-search with the full window.
            // Bypassing the re-search is safe if score >= beta, as it will trigger a cutoff anyway.
            if (score > alpha && pv_node && score < beta)
            {
                child = negamax(board, depth - 1, -beta, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
            }
        }

        if (control->stop)
        {
            --history->count;
            board_unmake_move(board, &undo);
            break;
        }

        int score = -child.score;
        legal_moves_searched++;

        --history->count;

        board_unmake_move(board, &undo);

        if (score > result.score || result.move == MOVE_NONE)
        {
            result.score = score;
            result.move = move;
            result.pv[0] = move;
            result.pv_length = 1;
            for (int j = 0; j < child.pv_length && result.pv_length < MAX_SEARCH_DEPTH; ++j)
            {
                result.pv[result.pv_length++] = child.pv[j];
            }
        }

        if (score > alpha)
        {
            alpha = score;
        }

        if (alpha >= beta)
        {
            // Record killer and update history if quiet move
            if (context != NULL && is_quiet)
            {
                if (ply >= 0 && ply < MAX_PLY_DEPTH)
                {
                    if (context->killer_moves[ply][0] != move)
                    {
                        context->killer_moves[ply][1] = context->killer_moves[ply][0];
                        context->killer_moves[ply][0] = move;
                    }
                }

                if (previous_move != MOVE_NONE)
                {
                    int prev_to = move_to(previous_move);
                    int prev_piece = board_piece_at(board, prev_to);
                    if (prev_piece >= 0 && prev_piece < PIECE_NB)
                    {
                        if (context->counter_moves[prev_piece][prev_to][0] != move)
                        {
                            context->counter_moves[prev_piece][prev_to][1] = context->counter_moves[prev_piece][prev_to][0];
                            context->counter_moves[prev_piece][prev_to][0] = move;
                        }
                    }
                }

                int bonus = history_bonus(depth);
                int cbonus = conthist_bonus(depth);
                int move_piece = board_piece_at(board, move_from(move));

                // Bonus for the cutoff move.
                if (move_piece >= 0 && move_piece < PIECE_NB)
                {
                    update_history_entry(&context->hh_table[move_piece][move_to(move)], bonus);
                    update_conthist(ss, move_piece, move_to(move), cbonus);
                }

                // Malus for all quiet moves searched before the cutoff.
                for (int q = 0; q < quiet_searched_count; ++q)
                {
                    Move qm = quiet_searched[q];
                    if (qm != move)
                    {
                        int qm_piece = board_piece_at(board, move_from(qm));
                        if (qm_piece >= 0 && qm_piece < PIECE_NB)
                        {
                            update_history_entry(&context->hh_table[qm_piece][move_to(qm)], -bonus);
                            update_conthist(ss, qm_piece, move_to(qm), -cbonus);
                        }
                    }
                }
            }

            break;
        }
    }

    if (!has_legal_move)
    {
        if (ss->excluded_move != MOVE_NONE)
        {
            result.score = alpha;
            return result;
        }

        if (!in_check && board_has_any_legal_move(board))
        {
            result.score = alpha;
            return result;
        }

        EvalTerminalState terminal_state = eval_terminal_state(board, false);
        if (terminal_state != EVAL_TERMINAL_NONE)
        {
            result.score = eval_terminal_score(terminal_state, ply);
            return result;
        }
    }

    if (context != NULL && ss->excluded_move == MOVE_NONE && !control->stop)
    {
        TranspositionScoreType score_type = transposition_score_type(result.score, alpha_orig, beta_orig);
        if (context->table != NULL)
        {
            transposition_table_store(context->table, board->hash, depth, result.score, score_type, result.move, in_check ? EVAL_NONE : raw_eval, ply);
        }

        if (!in_check && ss->static_eval != EVAL_NONE &&
            (result.move == MOVE_NONE || move_is_quiet(result.move)) &&
            !(score_type == TT_SCORE_LOWER && result.score <= ss->static_eval) &&
            !(score_type == TT_SCORE_UPPER && result.score >= ss->static_eval))
        {
            pawn_corr_update(context, board, depth, result.score - ss->static_eval);
        }
    }

    return result;
}

// Called between search_root and negamax
// Test every case for an opponent SQ, assume worst case
static SearchResult search_root_child(Board *board,
                                      int depth,
                                      int alpha,
                                      int beta,
                                      RepetitionHistory *history,
                                      SearchStats *stats,
                                      SearchStack *ss,
                                      SearchContext *context,
                                      SearchControl *control,
                                      bool lichess_draw_rules)
{
    int opp = board->side;
    int opp_pawn = (opp == WHITE) ? WHITE_PAWN : BLACK_PAWN;
    int opp_queen = (opp == WHITE) ? WHITE_QUEEN : BLACK_QUEEN;
    U64 opp_pawns = board->pieces[opp_pawn];

    if (board->sq_revealed[opp] || opp_pawns == 0ULL)
    {
        return negamax(board, depth, alpha, beta, history, stats, ss, context, control, lichess_draw_rules);
    }

    SearchResult best = {-MATE_SCORE - 1, MOVE_NONE, {0}, 0};
    U64 orig_hash = board->hash;
    int orig_opp_sq = board->sq_square[opp];
    U64 base_hash = orig_hash ^ (orig_opp_sq >= 0 ? ZOBRIST_SQ_KEYS[opp][orig_opp_sq] : 0ULL);
    int hist_idx = (history != NULL && history->count > 0) ? (history->count - 1) : -1;

    while (opp_pawns && !search_should_stop(control, stats->nodes))
    {
        // Movegen is converting pawn to queen
        int sq = bitboard_pop_lsb(&opp_pawns);
        U64 mask = 1ULL << sq;

        board->pieces[opp_pawn] &= ~mask;
        board->pieces[opp_queen] |= mask;
        board->squares[sq] = opp_queen;
        board->sq_square[opp] = sq;
        board->hash = base_hash ^ ZOBRIST_PIECES[opp_pawn][sq] ^ ZOBRIST_PIECES[opp_queen][sq] ^ ZOBRIST_SQ_KEYS[opp][sq];
        if (hist_idx >= 0)
            history->keys[hist_idx] = board->hash;

        SearchResult cand = negamax(board, depth, alpha, beta, history, stats, ss, context, control, lichess_draw_rules);

        board->pieces[opp_queen] &= ~mask;
        board->pieces[opp_pawn] |= mask;
        board->squares[sq] = opp_pawn;
        board->sq_square[opp] = orig_opp_sq;
        board->hash = orig_hash;
        if (hist_idx >= 0)
            history->keys[hist_idx] = orig_hash;

        if (control->stop)
            break;

        if (cand.score > best.score)
            best = cand;
        if (cand.score > alpha)
            alpha = cand.score;
        if (alpha >= beta)
            break;
    }

    if (best.score < -MATE_SCORE)
        best.score = alpha;
    return best;
}

SearchResult search_root(Board *board,
                         int depth,
                         int alpha,
                         int beta,
                         RepetitionHistory *history,
                         SearchStats *stats,
                         SearchContext *context,
                         SearchControl *control,
                         SearchMoveInfoCallback on_move_info,
                         void *user_data,
                         bool lichess_draw_rules,
                         const Move *excluded_moves,
                         int excluded_move_count,
                         const Move *search_moves,
                         int search_move_count)
{
    init_lmr();
    SearchResult result = {0, MOVE_NONE, {0}, 0};
    const int alpha_orig = alpha;
    const int beta_orig = beta;
    stats->hashfull = 0;

    SearchStack stack[MAX_PLY_DEPTH + STACK_OFFSET + 4];
    memset(stack, 0, sizeof(stack));
    for (int i = 0; i < STACK_OFFSET; ++i)
    {
        stack[i].static_eval = EVAL_NONE;
    }
    SearchStack *ss = stack + STACK_OFFSET;
    ss->ply = 0;
    ss->move = MOVE_NONE;
    int raw_eval = EVAL_NONE;
    if (!board_is_in_check(board, board->side))
    {
        TranspositionEntry root_entry = (context != NULL && context->table != NULL) ? transposition_table_lookup(context->table, board->hash) : (TranspositionEntry){0};
        if (root_entry.hash != 0 && root_entry.static_eval != EVAL_NONE)
        {
            raw_eval = root_entry.static_eval;
        }
        else
        {
            raw_eval = evaluate_position(board);
        }
        int static_eval = raw_eval + pawn_corr_score(context, board);
        if (static_eval >= MATE_SCORE - MAX_PLY_DEPTH)
            static_eval = MATE_SCORE - MAX_PLY_DEPTH - 1;
        else if (static_eval <= -MATE_SCORE + MAX_PLY_DEPTH)
            static_eval = -MATE_SCORE + MAX_PLY_DEPTH + 1;
        ss->static_eval = static_eval;
    }
    else
    {
        ss->static_eval = EVAL_NONE;
    }

    if (context != NULL && context->root_moves.count == 0)
    {
        root_moves_init(&context->root_moves, board, search_moves, search_move_count, context);
    }

    if (board_is_draw(board, history, 0, lichess_draw_rules))
    {
        result.score = 0;
        if (context != NULL && context->root_moves.count > 0)
        {
            for (int i = 0; i < context->root_moves.count; ++i)
            {
                Move m = context->root_moves.entries[i].move;
                if (move_is_in_list(m, excluded_moves, excluded_move_count))
                {
                    continue;
                }
                if (search_moves != NULL && search_move_count > 0 && !move_is_in_list(m, search_moves, search_move_count))
                {
                    continue;
                }
                result.move = m;
                result.pv[0] = m;
                result.pv_length = 1;
                break;
            }
        }
        return result;
    }

    int move_index = 0;
    int legal_moves_searched = 0;
    int total_root_moves = (context != NULL) ? context->root_moves.count : 0;

    for (int i = 0; i < total_root_moves; ++i)
    {
        Move move = context->root_moves.entries[i].move;

        if (search_should_stop(control, stats->nodes))
        {
            break;
        }

        if (move_is_in_list(move, excluded_moves, excluded_move_count))
        {
            continue;
        }

        if (search_moves != NULL && search_move_count > 0 && !move_is_in_list(move, search_moves, search_move_count))
        {
            continue;
        }

        Undo undo;
        int curr_index = move_index++;
        int move_piece = board_piece_at(board, move_from(move));

        if (!board_make_move(board, move, &undo))
        {
            continue;
        }

        if (on_move_info != NULL)
        {
            on_move_info(depth, curr_index + 1, move, user_data);
        }

        unsigned long long nodes_before = stats->nodes;

        U64 key = board->hash;
        if (!repetition_history_push(history, key))
        {
            board_unmake_move(board, &undo);
            continue;
        }

        (ss + 1)->ply = 1;
        (ss + 1)->move = move;
        (ss + 1)->static_eval = EVAL_NONE;
        (ss + 1)->excluded_move = MOVE_NONE;
        (ss + 1)->cont_entry = (context != NULL && move_piece >= 0 && move_piece < PIECE_NB) ? &context->cont_hist[move_piece][move_to(move)] : NULL;

        SearchResult child;
        if (legal_moves_searched == 0)
        {
            // First move is searched with the full window
            child = search_root_child(board, depth - 1, -beta, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
        }
        else
        {
            // Subsequent moves use a null window
            // Late Move Reductions (LMR)
            int r = 0;
            if (depth >= lmr_min_depth && move_is_quiet(move))
            {
                int d = depth > 63 ? 63 : depth;
                int m = legal_moves_searched > 255 ? 255 : legal_moves_searched;
                r = LMR[d][m];
            }

            if (r > 0)
            {
                child = search_root_child(board, depth - 1 - r, -alpha - 1, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
                if (control->stop)
                {
                    --history->count;
                    board_unmake_move(board, &undo);
                    break;
                }
                int score = -child.score;
                if (score > alpha)
                {
                    child = search_root_child(board, depth - 1, -alpha - 1, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
                }
            }
            else
            {
                child = search_root_child(board, depth - 1, -alpha - 1, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
            }

            if (control->stop)
            {
                --history->count;
                board_unmake_move(board, &undo);
                break;
            }

            int score = -child.score;

            // If the null-window search fails high, re-search with the full window.
            if (score > alpha && score < beta)
            {
                child = search_root_child(board, depth - 1, -beta, -alpha, history, stats, ss + 1, context, control, lichess_draw_rules);
            }
        }

        if (control->stop)
        {
            --history->count;
            board_unmake_move(board, &undo);
            break;
        }

        int score = -child.score;
        legal_moves_searched++;

        --history->count;
        board_unmake_move(board, &undo);

        unsigned long long nodes_spent = stats->nodes - nodes_before;
        if (context != NULL)
        {
            context->root_moves.entries[i].nodes += nodes_spent;
            context->root_moves.entries[i].score = score;

            if (legal_moves_searched == 1 || score > alpha)
            {
                context->root_moves.entries[i].pv[0] = move;
                context->root_moves.entries[i].pv_length = 1;
                for (int j = 0; j < child.pv_length && context->root_moves.entries[i].pv_length < MAX_SEARCH_DEPTH; ++j)
                {
                    context->root_moves.entries[i].pv[context->root_moves.entries[i].pv_length++] = child.pv[j];
                }
            }
        }

        if (score > result.score || result.move == MOVE_NONE)
        {
            result.score = score;
            result.move = move;
            result.pv[0] = move;
            result.pv_length = 1;
            for (int j = 0; j < child.pv_length && result.pv_length < MAX_SEARCH_DEPTH; ++j)
            {
                result.pv[result.pv_length++] = child.pv[j];
            }
        }

        if (score > alpha)
        {
            alpha = score;
        }

        if (alpha >= beta)
        {
            break;
        }
    }

    if (context != NULL && !control->stop)
    {
        root_moves_sort(&context->root_moves, excluded_move_count);
        // hashfull of 0 means empty TT, 1000 means full TT
        stats->hashfull = (context->table != NULL) ? transposition_table_hashfull(context->table) : 0;
    }

    if (legal_moves_searched == 0)
    {
        EvalTerminalState terminal_state = eval_terminal_state(board, false);
        if (terminal_state != EVAL_TERMINAL_NONE)
        {
            result.score = eval_terminal_score(terminal_state, 0);
            return result;
        }
    }

    if (context != NULL && !control->stop && excluded_move_count == 0 && search_move_count == 0) // Don't store to TT with excluded moves
    {
        TranspositionScoreType score_type = transposition_score_type(result.score, alpha_orig, beta_orig);
        if (context->table != NULL)
        {
            transposition_table_store(context->table, board->hash, depth, result.score, score_type, result.move, board_is_in_check(board, board->side) ? EVAL_NONE : raw_eval, 0);
        }

        if (!board_is_in_check(board, board->side) && ss->static_eval != EVAL_NONE &&
            (result.move == MOVE_NONE || move_is_quiet(result.move)) &&
            !(score_type == TT_SCORE_LOWER && result.score <= ss->static_eval) &&
            !(score_type == TT_SCORE_UPPER && result.score >= ss->static_eval))
        {
            pawn_corr_update(context, board, depth, result.score - ss->static_eval);
        }
    }

    return result;
}
