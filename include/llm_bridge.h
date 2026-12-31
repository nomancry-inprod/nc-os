#ifndef LLM_BRIDGE_H
#define LLM_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define LLM_DEFAULT_IP_0  10U
#define LLM_DEFAULT_IP_1  0U
#define LLM_DEFAULT_IP_2  2U
#define LLM_DEFAULT_IP_3  2U
#define LLM_DEFAULT_PORT  11434U
#define LLM_DEFAULT_PATH  "/api/generate"
#define LLM_DEFAULT_MODEL "qwen2.5:0.5b"

#define LLM_PATH_MAX      64U
#define LLM_MODEL_MAX     64U
#define LLM_BODY_MAX      1024U

typedef struct {
    uint8_t  host_ip[4];
    uint16_t port;
    char     path[LLM_PATH_MAX];
    char     model[LLM_MODEL_MAX];
} llm_config_t;

void   llm_config_default(llm_config_t *cfg);
size_t llm_build_http_request(const llm_config_t *cfg, const char *prompt,
                              char *out, size_t out_cap);
bool   llm_extract_response(const char *http_resp, char *out, size_t out_cap);

#endif /* LLM_BRIDGE_H */
