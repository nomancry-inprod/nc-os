#include "platform.h"
#include "ncos.h"
#include "q16.h"

/*
 * NC-OS Bare-Metal Q16.16 Associative Vector Memory (In-Kernel RAG)
 * Stores up to 24 facts indexed by 32-dim hashed Q16.16 embeddings.
 */

#define VEC_DIM 32U

typedef struct {
    bool  used;
    q16_t emb[VEC_DIM];
    char  text[AI_MEM_TEXT_MAX];
} vec_entry_t;

static vec_entry_t g_vmem[AI_MEM_MAX_ITEMS];

static uint32_t vhash(const char *s, size_t len) {
    uint32_t h = 2166136261U;
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= (uint32_t)(unsigned char)ktolower(s[i]);
        h *= 16777619U;
    }
    return h;
}

static bool embed_text(const char *text, q16_t out[VEC_DIM]) {
    size_t i = 0;
    size_t len;
    size_t hits = 0U;
    size_t d;

    kmemset(out, 0, sizeof(q16_t) * VEC_DIM);
    if (!text) {
        return false;
    }
    len = kstrlen(text);
    while (i < len) {
        size_t start;
        while (i < len && (text[i] == ' ' || text[i] == '\t' || text[i] == ',' || text[i] == '.')) {
            i++;
        }
        start = i;
        while (i < len && text[i] != ' ' && text[i] != '\t' && text[i] != ',' && text[i] != '.') {
            i++;
        }
        if (i > start) {
            uint32_t h = vhash(text + start, i - start);
            size_t b1 = (size_t)(h % VEC_DIM);
            size_t b2 = (size_t)((h >> 9) % VEC_DIM);
            out[b1] = q16_add(out[b1], Q16_ONE);
            out[b2] = q16_add(out[b2], Q16_HALF);
            hits++;
        }
    }
    if (hits == 0U) {
        return false;
    }
    {
        q16_t l1 = 0;
        for (d = 0; d < VEC_DIM; d++) {
            l1 = q16_add(l1, out[d]);
        }
        if (l1 > 0) {
            for (d = 0; d < VEC_DIM; d++) {
                out[d] = q16_div(out[d], l1);
            }
        }
    }
    return true;
}

void ai_mem_init(void) {
    kmemset(g_vmem, 0, sizeof(g_vmem));
}

bool ai_mem_remember(const char *fact) {
    q16_t emb[VEC_DIM];
    size_t i;
    if (!fact || !embed_text(fact, emb)) {
        return false;
    }
    for (i = 0; i < AI_MEM_MAX_ITEMS; i++) {
        if (!g_vmem[i].used) {
            g_vmem[i].used = true;
            kmemcpy(g_vmem[i].emb, emb, sizeof(emb));
            kstrncpy(g_vmem[i].text, fact, AI_MEM_TEXT_MAX);
            return true;
        }
    }
    return false;
}

bool ai_mem_recall(const char *query, ai_mem_hit_t *out) {
    q16_t qemb[VEC_DIM];
    size_t i;
    size_t d;
    int best_idx = -1;
    q16_t best_score = 0;

    if (!query || !out || !embed_text(query, qemb)) {
        return false;
    }
    for (i = 0; i < AI_MEM_MAX_ITEMS; i++) {
        if (g_vmem[i].used) {
            q16_t dot = 0;
            for (d = 0; d < VEC_DIM; d++) {
                if (qemb[d] != 0 && g_vmem[i].emb[d] != 0) {
                    dot = q16_add(dot, q16_mul(qemb[d], g_vmem[i].emb[d]));
                }
            }
            if (dot > best_score) {
                best_score = dot;
                best_idx   = (int)i;
            }
        }
    }
    if (best_idx < 0) {
        return false;
    }
    out->score_q16 = best_score;
    kstrncpy(out->text, g_vmem[best_idx].text, AI_MEM_TEXT_MAX);
    return true;
}

size_t ai_mem_count(void) {
    size_t c = 0U;
    size_t i;
    for (i = 0; i < AI_MEM_MAX_ITEMS; i++) {
        if (g_vmem[i].used) {
            c++;
        }
    }
    return c;
}

#define AI_MEM_MAGIC 0x4D4D434EU /* 'NCMM' */

typedef struct {
    uint32_t magic;
    uint32_t count;
    uint32_t crc32;
    char     texts[AI_MEM_MAX_ITEMS][AI_MEM_TEXT_MAX];
} ai_mem_blob_t;

size_t ai_mem_serialize_size(void) {
    return sizeof(ai_mem_blob_t);
}

bool ai_mem_serialize(uint8_t *buf, size_t cap, size_t *out_len) {
    ai_mem_blob_t blob;
    size_t i;
    uint32_t n = 0U;

    if (!buf || cap < sizeof(ai_mem_blob_t)) {
        return false;
    }
    kmemset(&blob, 0, sizeof(blob));
    blob.magic = AI_MEM_MAGIC;
    for (i = 0; i < AI_MEM_MAX_ITEMS; i++) {
        if (g_vmem[i].used && n < AI_MEM_MAX_ITEMS) {
            kstrncpy(blob.texts[n], g_vmem[i].text, AI_MEM_TEXT_MAX);
            n++;
        }
    }
    blob.count = n;
    blob.crc32 = kcrc32(blob.texts, sizeof(blob.texts));
    kmemcpy(buf, &blob, sizeof(blob));
    if (out_len) {
        *out_len = sizeof(blob);
    }
    return true;
}

bool ai_mem_deserialize(const uint8_t *buf, size_t len) {
    ai_mem_blob_t blob;
    uint32_t crc;
    uint32_t i;

    if (!buf || len < sizeof(ai_mem_blob_t)) {
        return false;
    }
    kmemcpy(&blob, buf, sizeof(blob));
    if (blob.magic != AI_MEM_MAGIC || blob.count > AI_MEM_MAX_ITEMS) {
        return false;
    }
    crc = kcrc32(blob.texts, sizeof(blob.texts));
    if (crc != blob.crc32) {
        return false;
    }
    ai_mem_init();
    for (i = 0; i < blob.count; i++) {
        blob.texts[i][AI_MEM_TEXT_MAX - 1U] = '\0';
        if (!ai_mem_remember(blob.texts[i])) {
            ai_mem_init();
            return false;
        }
    }
    return true;
}

#ifndef NCOS_HOST_TEST
bool ai_mem_persist_disk(void) {
    size_t need = ai_mem_serialize_size();
    size_t nsec = (need + 511U) / 512U;
    uint8_t *buf;
    size_t out_len = 0U;
    size_t i;

    if (!block_ready()) {
        return false;
    }
    buf = (uint8_t *)kcalloc(nsec, 512U);
    if (!buf) {
        return false;
    }
    if (!ai_mem_serialize(buf, nsec * 512U, &out_len)) {
        kfree(buf);
        return false;
    }
    for (i = 0; i < nsec; i++) {
        if (!block_write_sector(AI_MEM_DISK_START_SEC + (uint64_t)i, buf + i * 512U)) {
            kfree(buf);
            return false;
        }
    }
    kfree(buf);
    return true;
}

bool ai_mem_load_disk(void) {
    size_t need = ai_mem_serialize_size();
    size_t nsec = (need + 511U) / 512U;
    uint8_t *buf;
    size_t i;
    bool ok;

    if (!block_ready()) {
        return false;
    }
    buf = (uint8_t *)kcalloc(nsec, 512U);
    if (!buf) {
        return false;
    }
    for (i = 0; i < nsec; i++) {
        if (!block_read_sector(AI_MEM_DISK_START_SEC + (uint64_t)i, buf + i * 512U)) {
            kfree(buf);
            return false;
        }
    }
    ok = ai_mem_deserialize(buf, nsec * 512U);
    kfree(buf);
    return ok;
}
#endif
