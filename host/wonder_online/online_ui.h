#ifndef WONDER_ONLINE_UI_H
#define WONDER_ONLINE_UI_H
#include <stdint.h>
enum { WONDER_UI_GET, WONDER_UI_NAME, WONDER_UI_ENABLE, WONDER_UI_PRIVACY };
typedef struct WonderOnlineView {
    char name[33];
    char status[160];
    int enabled, privacy;
} WonderOnlineView;
#ifdef __cplusplus
extern "C" {
#endif
const uint64_t *wonder_profile_uid(void);
const uint64_t *wonder_profile_save_uid(void);
void wonder_profile_name(char *, unsigned);
int wonder_profile_enabled(void);
int wonder_profile_privacy(void);
int wonder_profile_available(void);
int wonder_profile_set_name(const char *);
int wonder_profile_set_enabled(int);
int wonder_profile_set_privacy(int);
void wonder_profile_fingerprint(char *, unsigned);
int wonder_online_auto(void);
void wonder_online_set_logger(void (*)(const char *));
void wonder_online_set_listener(void (*)(void));
uint32_t wonder_online_identity(void);
int wonder_online_prepare_host(const void *security, unsigned capacity);
int wonder_online_publish_info(const void *info, const unsigned char *filters, unsigned filter_count,
                               const unsigned char *addresses, unsigned address_count);
uint32_t wonder_online_node_ip(int node);
int wonder_online_ip_node(uint32_t ip);
int wonder_online_scan(void *, unsigned);
int wonder_online_prepare_join(const void *intent, const void *session, const void *security, unsigned version, int *refusal);
void wonder_online_disconnect(void);
int wonder_online_node(void);
int wonder_online_lost_reason(void);
int wonder_online_info(void *);
int wonder_online_reject(int node);
int wonder_online_send(int node, uint16_t source_port, uint16_t port, const void *, unsigned);
int wonder_online_receive(void *, unsigned, uint16_t port, unsigned accepted, int *source, uint16_t *source_port);
unsigned wonder_online_open_mask(void);
#ifdef __cplusplus
}
#endif
#endif
