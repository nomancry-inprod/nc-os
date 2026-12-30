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

/* ---- 2-Head Quantized Q16.16 Tiny Transformer Block (MHA + Residual + Norm + FFN) ---- */
#define XFORM_HEAD_DIM (ATTN_DIM / ATTN_HEADS)
#define XFORM_FFN_DIM  16U

static q16_t g_wo[ATTN_DIM][ATTN_DIM];
static q16_t g_ff1[XFORM_FFN_DIM][ATTN_DIM];
static q16_t g_ff2[ATTN_DIM][XFORM_FFN_DIM];
static bool  g_xform_ready = false;

static void xform_init_weights(void) {
    uint32_t seed = 0x7F051234U;
    size_t i;
    size_t j;
    if (!g_attn_ready) {
        ai_attn_init();
    }
    for (i = 0; i < ATTN_DIM; i++) {
        for (j = 0; j < ATTN_DIM; j++) {
            seed = seed * 1664525U + 1013904223U;
            g_wo[i][j] = (i == j) ? Q16_HALF : (q16_t)(((int32_t)(seed >> 16) % 12288) - 6144);
        }
    }
    for (i = 0; i < XFORM_FFN_DIM; i++) {
        for (j = 0; j < ATTN_DIM; j++) {
            seed = seed * 1664525U + 1013904223U;
            g_ff1[i][j] = (q16_t)(((int32_t)(seed >> 16) % 24576) - 12288);
        }
    }
    for (i = 0; i < ATTN_DIM; i++) {
        for (j = 0; j < XFORM_FFN_DIM; j++) {
            seed = seed * 1664525U + 1013904223U;
            g_ff2[i][j] = (q16_t)(((int32_t)(seed >> 16) % 16384) - 8192);
        }
    }
    g_xform_ready = true;
}

static void q16_layernorm(q16_t v[ATTN_DIM]) {
    q16_t mean = 0;
    q16_t l1 = 0;
    size_t d;
    for (d = 0; d < ATTN_DIM; d++) {
        mean = q16_add(mean, v[d]);
    }
    mean = q16_div(mean, q16_from_int(ATTN_DIM));
    for (d = 0; d < ATTN_DIM; d++) {
        q16_t diff = q16_sub(v[d], mean);
        v[d] = diff;
        l1 = q16_add(l1, diff < 0 ? q16_sub(0, diff) : diff);
    }
    l1 = q16_add(q16_div(l1, q16_from_int(ATTN_DIM)), 1024); /* eps ~= 0.015 */
    for (d = 0; d < ATTN_DIM; d++) {
        v[d] = q16_div(v[d], l1);
    }
}

bool ai_transformer_forward(const char *sentence, ai_xform_result_t *out) {
    q16_t x[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t q[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t k[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t v[ATTN_MAX_TOKENS][ATTN_DIM];
    q16_t mha_out[ATTN_MAX_TOKENS][ATTN_DIM];
    size_t i = 0;
    size_t len;
    size_t n = 0;
    size_t h;
    size_t t;
    size_t u;
    size_t d;

    if (!g_xform_ready) {
        xform_init_weights();
    }
    if (!sentence || !out) {
        return false;
    }

    len = kstrlen(sentence);
    kmemset(out, 0, sizeof(*out));
    kmemset(mha_out, 0, sizeof(mha_out));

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
            token_embed(out->tokens[n], tlen, x[n]);
            matvec(g_wq, x[n], q[n]);
            matvec(g_wk, x[n], k[n]);
            matvec(g_wv, x[n], v[n]);
            n++;
        }
    }
    if (n == 0U) {
        return false;
    }
    out->num_tokens = n;

    /* 2-Head Scaled Dot-Product Self-Attention (1 / sqrt(4) = 0.5 = Q16_HALF) */
    for (h = 0; h < ATTN_HEADS; h++) {
        size_t off = h * XFORM_HEAD_DIM;
        q16_t col_sum[ATTN_MAX_TOKENS];
        q16_t best_col = Q16_MIN;
        size_t best_idx = 0U;
        kmemset(col_sum, 0, sizeof(col_sum));

        for (t = 0; t < n; t++) {
            q16_t logits[ATTN_MAX_TOKENS];
            q16_t max_l = Q16_MIN;
            q16_t sum_exp = 0;

            for (u = 0; u < n; u++) {
                q16_t dot = 0;
                for (d = 0; d < XFORM_HEAD_DIM; d++) {
                    dot = q16_add(dot, q16_mul(q[t][off + d], k[u][off + d]));
                }
                logits[u] = q16_mul(dot, Q16_HALF);
                if (logits[u] > max_l) {
                    max_l = logits[u];
                }
            }
            for (u = 0; u < n; u++) {
                q16_t e = q16_exp_neg(q16_sub(logits[u], max_l));
                out->head_weights_q16[h][t][u] = e;
                sum_exp = q16_add(sum_exp, e);
            }
            if (sum_exp > 0) {
                for (u = 0; u < n; u++) {
                    q16_t w = q16_div(out->head_weights_q16[h][t][u], sum_exp);
                    out->head_weights_q16[h][t][u] = w;
                    col_sum[u] = q16_add(col_sum[u], w);
                    for (d = 0; d < XFORM_HEAD_DIM; d++) {
                        mha_out[t][off + d] = q16_add(mha_out[t][off + d], q16_mul(w, v[u][off + d]));
                    }
                }
            }
        }
        for (u = 0; u < n; u++) {
            if (col_sum[u] > best_col) {
                best_col = col_sum[u];
                best_idx = u;
            }
        }
        out->head_focus_idx[h] = best_idx;
    }

    /* Output Projection + Residual + LayerNorm + Position-wise ReLU FFN + Residual */
    for (t = 0; t < n; t++) {
        q16_t proj[ATTN_DIM];
        q16_t hidden[XFORM_FFN_DIM];
        q16_t ffn_out[ATTN_DIM];
        size_t f;

        matvec(g_wo, mha_out[t], proj);
        for (d = 0; d < ATTN_DIM; d++) {
            x[t][d] = q16_add(x[t][d], proj[d]);
        }
        q16_layernorm(x[t]);

        for (f = 0; f < XFORM_FFN_DIM; f++) {
            q16_t acc = 0;
            for (d = 0; d < ATTN_DIM; d++) {
                acc = q16_add(acc, q16_mul(g_ff1[f][d], x[t][d]));
            }
            hidden[f] = (acc > 0) ? acc : 0; /* ReLU */
        }
        for (d = 0; d < ATTN_DIM; d++) {
            q16_t acc = 0;
            for (f = 0; f < XFORM_FFN_DIM; f++) {
                acc = q16_add(acc, q16_mul(g_ff2[d][f], hidden[f]));
            }
            ffn_out[d] = acc;
            x[t][d] = q16_add(x[t][d], ffn_out[d]);
        }
        q16_layernorm(x[t]);

        for (d = 0; d < ATTN_DIM; d++) {
            out->context_q16[d] = q16_add(out->context_q16[d], x[t][d]);
        }
    }

    for (d = 0; d < ATTN_DIM; d++) {
        out->context_q16[d] = q16_div(out->context_q16[d], q16_from_int((int32_t)n));
    }
    return true;
}
