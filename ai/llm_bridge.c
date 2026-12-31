#include "llm_bridge.h"
#include "ncos.h"

static bool buf_append_char(char *out, size_t cap, size_t *pos, char c) {
    if (*pos + 1U >= cap) {
        return false;
    }
    out[*pos] = c;
    (*pos)++;
    out[*pos] = '\0';
    return true;
}

static bool buf_append_bytes(char *out, size_t cap, size_t *pos,
                             const char *src, size_t len) {
    if (*pos + len >= cap) {
        return false;
    }
    if (len > 0U) {
        kmemcpy(out + *pos, src, len);
        *pos += len;
    }
    out[*pos] = '\0';
    return true;
}

static bool buf_append_str(char *out, size_t cap, size_t *pos, const char *s) {
    return buf_append_bytes(out, cap, pos, s, kstrlen(s));
}

static bool buf_append_u32(char *out, size_t cap, size_t *pos, uint32_t val) {
    char tmp[12];
    size_t n = 0U;

    if (val == 0U) {
        return buf_append_char(out, cap, pos, '0');
    }
    while (val > 0U && n < sizeof(tmp)) {
        tmp[n++] = (char)('0' + (val % 10U));
        val /= 10U;
    }
    while (n > 0U) {
        n--;
        if (!buf_append_char(out, cap, pos, tmp[n])) {
            return false;
        }
    }
    return true;
}

static bool buf_append_json_escaped(char *out, size_t cap, size_t *pos,
                                    const char *s) {
    size_t i = 0U;

    while (s[i] != '\0') {
        char c = s[i++];
        const char *esc = NULL;

        switch (c) {
            case '"':  esc = "\\\""; break;
            case '\\': esc = "\\\\"; break;
            case '\n': esc = "\\n";  break;
            case '\r': esc = "\\r";  break;
            case '\t': esc = "\\t";  break;
            default:   break;
        }

        if (esc != NULL) {
            if (!buf_append_bytes(out, cap, pos, esc, 2U)) {
                return false;
            }
        } else if ((unsigned char)c >= 0x20U) {
            if (!buf_append_char(out, cap, pos, c)) {
                return false;
            }
        }
    }
    return true;
}

void llm_config_default(llm_config_t *cfg) {
    size_t path_len;
    size_t model_len;

    if (cfg == NULL) {
        return;
    }
    kmemset(cfg, 0, sizeof(*cfg));
    cfg->host_ip[0] = LLM_DEFAULT_IP_0;
    cfg->host_ip[1] = LLM_DEFAULT_IP_1;
    cfg->host_ip[2] = LLM_DEFAULT_IP_2;
    cfg->host_ip[3] = LLM_DEFAULT_IP_3;
    cfg->port = LLM_DEFAULT_PORT;

    path_len = kstrlen(LLM_DEFAULT_PATH);
    if (path_len >= LLM_PATH_MAX) {
        path_len = LLM_PATH_MAX - 1U;
    }
    kmemcpy(cfg->path, LLM_DEFAULT_PATH, path_len);
    cfg->path[path_len] = '\0';

    model_len = kstrlen(LLM_DEFAULT_MODEL);
    if (model_len >= LLM_MODEL_MAX) {
        model_len = LLM_MODEL_MAX - 1U;
    }
    kmemcpy(cfg->model, LLM_DEFAULT_MODEL, model_len);
    cfg->model[model_len] = '\0';
}

size_t llm_build_http_request(const llm_config_t *cfg, const char *prompt,
                              char *out, size_t out_cap) {
    char body[LLM_BODY_MAX];
    size_t bpos = 0U;
    size_t opos = 0U;
    llm_config_t def;
    const llm_config_t *c = cfg;

    if (out == NULL || out_cap == 0U) {
        return 0U;
    }
    out[0] = '\0';

    if (prompt == NULL) {
        return 0U;
    }
    if (c == NULL) {
        llm_config_default(&def);
        c = &def;
    }

    body[0] = '\0';
    if (!buf_append_str(body, sizeof(body), &bpos, "{\"model\":\"") ||
        !buf_append_json_escaped(body, sizeof(body), &bpos, c->model) ||
        !buf_append_str(body, sizeof(body), &bpos, "\",\"prompt\":\"") ||
        !buf_append_json_escaped(body, sizeof(body), &bpos, prompt) ||
        !buf_append_str(body, sizeof(body), &bpos, "\",\"stream\":false}")) {
        out[0] = '\0';
        return 0U;
    }

    if (!buf_append_str(out, out_cap, &opos, "POST ") ||
        !buf_append_str(out, out_cap, &opos, c->path) ||
        !buf_append_str(out, out_cap, &opos, " HTTP/1.0\r\nHost: ") ||
        !buf_append_u32(out, out_cap, &opos, (uint32_t)c->host_ip[0]) ||
        !buf_append_char(out, out_cap, &opos, '.') ||
        !buf_append_u32(out, out_cap, &opos, (uint32_t)c->host_ip[1]) ||
        !buf_append_char(out, out_cap, &opos, '.') ||
        !buf_append_u32(out, out_cap, &opos, (uint32_t)c->host_ip[2]) ||
        !buf_append_char(out, out_cap, &opos, '.') ||
        !buf_append_u32(out, out_cap, &opos, (uint32_t)c->host_ip[3]) ||
        !buf_append_char(out, out_cap, &opos, ':') ||
        !buf_append_u32(out, out_cap, &opos, (uint32_t)c->port) ||
        !buf_append_str(out, out_cap, &opos,
                        "\r\nContent-Type: application/json\r\nContent-Length: ") ||
        !buf_append_u32(out, out_cap, &opos, (uint32_t)bpos) ||
        !buf_append_str(out, out_cap, &opos, "\r\nConnection: close\r\n\r\n") ||
        !buf_append_bytes(out, out_cap, &opos, body, bpos)) {
        out[0] = '\0';
        return 0U;
    }

    return opos;
}

static bool is_json_ws(char c) {
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n');
}

static const char *skip_http_headers(const char *http_resp) {
    const char *p = http_resp;

    if (kstrncmp(p, "HTTP/", 5U) != 0) {
        return p;
    }
    while (*p != '\0') {
        if (p[0] == '\r' && p[1] == '\n' && p[2] == '\r' && p[3] == '\n') {
            return p + 4;
        }
        if (p[0] == '\n' && p[1] == '\n') {
            return p + 2;
        }
        p++;
    }
    return NULL;
}

bool llm_extract_response(const char *http_resp, char *out, size_t out_cap) {
    static const char key[] = "\"response\"";
    const size_t key_len = sizeof(key) - 1U;
    const char *body;
    const char *p;
    size_t opos = 0U;

    if (http_resp == NULL || out == NULL || out_cap == 0U) {
        return false;
    }
    out[0] = '\0';

    body = skip_http_headers(http_resp);
    if (body == NULL) {
        return false;
    }

    p = body;
    while (*p != '\0') {
        if (kstrncmp(p, key, key_len) == 0) {
            const char *q = p + key_len;
            while (is_json_ws(*q)) {
                q++;
            }
            if (*q == ':') {
                q++;
                while (is_json_ws(*q)) {
                    q++;
                }
                if (*q == '"') {
                    q++;
                    while (*q != '\0') {
                        char c = *q++;
                        if (c == '"') {
                            out[opos] = '\0';
                            return true;
                        }
                        if (c == '\\') {
                            char esc = *q;
                            if (esc == '\0') {
                                out[0] = '\0';
                                return false;
                            }
                            q++;
                            switch (esc) {
                                case 'n':  c = '\n'; break;
                                case 'r':  c = '\r'; break;
                                case 't':  c = '\t'; break;
                                case '"':  c = '"';  break;
                                case '\\': c = '\\'; break;
                                case '/':  c = '/';  break;
                                default:   c = esc;  break;
                            }
                        }
                        if (opos + 1U >= out_cap) {
                            out[opos] = '\0';
                            return true;
                        }
                        out[opos++] = c;
                    }
                    out[0] = '\0';
                    return false;
                }
            }
        }
        p++;
    }

    out[0] = '\0';
    return false;
}
