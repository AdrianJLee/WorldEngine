#pragma once

#include <juice/juice.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// One relay per process. Snapshot and control calls synchronize with libjuice's
// worker. Addresses are in network byte order, durations in milliseconds.
enum { WE_RELAY_CAPACITY = 1000 };

typedef struct {
    uint64_t udp_in, udp_out, forwarded, delivered;
    uint64_t auth_denied, quota_denied, policy_denied, rate_denied, drain_denied;
    uint64_t remaining_ms;
    int active, grants, draining, failed;
} we_relay_status;

juice_server_t *we_relay_open(const juice_server_config_t *config, uint32_t local_ip,
                              uint32_t external_ip, uint32_t rate, uint32_t lifetime_ms);
uint16_t we_relay_port(juice_server_t *server);
int we_relay_grant(juice_server_t *server, const juice_server_credentials_t *credentials);
void we_relay_drain(juice_server_t *server, uint32_t grace_ms);
we_relay_status we_relay_snapshot(juice_server_t *server);
void we_relay_close(juice_server_t *server);

#ifdef __cplusplus
}
#endif
