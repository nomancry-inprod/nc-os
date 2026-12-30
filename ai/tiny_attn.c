#include "ncos.h"
#include "q16.h"

/*
 * NC-OS Bare-Metal Q16.16 Single-Head Scaled Dot-Product Self-Attention Engine
 * Zero FPU/SSE, deterministic fixed-point Q/K/V projections + softmax(QK^T / sqrt(d)) * V
 */

static q16_t g_wq[ATTN_DIM][ATTN_DIM];
static q16_t g_wk[ATTN_DIM][ATTN_DIM];
static q16_t g_wv[ATTN_DIM][ATTN_DIM];
static bool  g_attn_ready = false;

static uint32_t tok_hash(const char *s, size_t len) {
    uint32_t h = 2166136261U;
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= (uint32_t)(unsigned char)ktolower(s[i]);
        h *= 16777619U;
    }
    return h;
}

static void token_embed(const char *tok, size_t len, q16_t emb[ATTN_DIM]) {
    uint32_t h = tok_hash(tok, len);
    size_t d;
    for (d = 0; d < ATTN_DIM; d++) {
        h = h * 1664525U + 1013904223U;
        /* Value in [-0.75, +0.75] */
        emb[d] = (q16_t)(((int32_t)(h >> 16) % 98304) - 49152);
    }
}

void ai_attn_init(void) {
    uint32_t seed = 0x51A77E01U;
    size_t i;
    size_t j;
    for (i = 0; i < ATTN_DIM; i++) {
        for (j = 0; j < ATTN_DIM; j++) {
            seed = seed * 1664525U + 1013904223U;
            g_wq[i][j] = (i == j) ? Q16_HALF : (q16_t)(((int32_t)(seed >> 16) % 16384) - 8192);
            seed = seed * 1664525U + 1013904223U;
            g_wk[i][j] = (i == j) ? Q16_HALF : (q16_t)(((int32_t)(seed >> 16) % 16384) - 8192);
            seed = seed * 1664525U + 1013904223U;
            g_wv[i][j] = (i == j) ? Q16_HALF : (q16_t)(((int32_t)(seed >> 16) % 16384) - 8192);
        }
    }
    g_attn_ready = true;
}

static void matvec(q16_t mat[ATTN_DIM][ATTN_DIM], const q16_t x[ATTN_DIM], q16_t y[ATTN_DIM]) {
    size_t i;
    size_t j;
    for (i = 0; i < ATTN_DIM; i++) {
        q16_t acc = 0;
        for (j = 0; j < ATTN_DIM; j++) {
            acc = q16_add(acc, q16_mul(mat[i][j], x[j]));
        }
        y[i] = acc;
    }
}

bool ai_attn_forward(const char *sentence, ai_attn_result_t *out) {
    q16_t q[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t k[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t v[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t emb[ATTN_DIM];
    size_t i = 0;
    size_t len;
    size_t n = 0;
    size_t t;
    size_t u;
    size_t d;
    /* 1 / sqrt(8) ~= 0.35355 -> 23170 in Q16.16 */
    const q16_t inv_sqrt_d = 23170;

    if (!g_attn_ready) {
        ai_attn_init();
    }
    if (!sentence || !out) {
        return false;
    }

    len = kstrlen(sentence);
    kmemset(out, 0, sizeof(*out));

    while (i < len && n < ATTN_MAX_TOKENS) {
        size_t start;
        while (i < len && (sentence[i] == ' ' || sentence[i] == '\t')) {
            i++;
        }
        start = i;
        while (i < len && sentence[i] != ' ' && sentence[i] != '\t') {
            i++;
        }
        if (i > start) {
            size_t tlen = i - start;
            if (tlen >= ATTN_TOK_LEN) {
                tlen = ATTN_TOK_LEN - 1U;
            }
            kmemcpy(out->tokens[n], sentence + start, tlen);
            out->tokens[n][tlen] = '\0';
            token_embed(out->tokens[n], tlen, emb);
            matvec(g_wq, emb, q[n]);
            matvec(g_wk, emb, k[n]);
            matvec(g_wv, emb, v[n]);
            n++;
        }
    }

    if (n == 0U) {
        return false;
    }
    out->num_tokens = n;

    /* Scaled dot-product attention with numerically stable Q16 softmax */
    for (t = 0; t < n; t++) {
        q16_t logits[ATTN_MAX_TOKENS];
        q16_t max_l = Q16_MIN;
        q16_t sum_exp = 0;

        for (u = 0; u < n; u++) {
            q16_t dot = 0;
            for (d = 0; d < ATTN_DIM; d++) {
                dot = q16_add(dot, q16_mul(q[t][d], k[u][d]));
            }
            logits[u] = q16_mul(dot, inv_sqrt_d);
            if (logits[u] > max_l) {
                max_l = logits[u];
            }
        }

        for (u = 0; u < n; u++) {
            q16_t e = q16_exp_neg(q16_sub(logits[u], max_l));
            out->weights_q16[t][u] = e;
            sum_exp = q16_add(sum_exp, e);
        }

        if (sum_exp > 0) {
            for (u = 0; u < n; u++) {
                out->weights_q16[t][u] = q16_div(out->weights_q16[t][u], sum_exp);
            }
        }
    }

    /* Mean-pooled attended context vector + top attended token */
    {
        q16_t col_sum[ATTN_MAX_TOKENS];
        q16_t best_col = Q16_MIN;
        size_t best_idx = 0U;
        kmemset(col_sum, 0, sizeof(col_sum));

        for (t = 0; t < n; t++) {
            for (u = 0; u < n; u++) {
                q16_t w = out->weights_q16[t][u];
                col_sum[u] = q16_add(col_sum[u], w);
                for (d = 0; d < ATTN_DIM; d++) {
                    out->context_q16[d] = q16_add(out->context_q16[d], q16_mul(w, v[u][d]));
                }
            }
        }

        for (d = 0; d < ATTN_DIM; d++) {
            out->context_q16[d] = q16_div(out->context_q16[d], q16_from_int((int32_t)n));
        }

        for (u = 0; u < n; u++) {
            if (col_sum[u] > best_col) {
                best_col = col_sum[u];
                best_idx = u;
            }
        }
        out->top_focus_idx = best_idx;
    }

    return true;
}
