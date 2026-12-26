// Build a private instance of the pinned MPL-2.0 libjuice server. Only this
// translation unit sees the I/O hooks. The stock server and ICE client in the
// static library keep their original symbols, including in fixture builds.
#define server_create we_juice_create
#define server_do_destroy we_juice_do_destroy
#define server_destroy we_juice_destroy
#define server_get_port we_juice_get_port
#define server_add_credentials we_juice_add_credentials
#define server_do_add_credentials we_juice_do_add_credentials
#define server_run we_juice_run
#define server_send we_juice_send
#define server_stun_send we_juice_stun_send
#define server_recv we_juice_recv
#define server_forward we_juice_forward
#define server_input we_juice_input
#define server_interrupt we_juice_interrupt
#define server_bookkeeping we_juice_bookkeeping
#define server_get_nonce we_juice_get_nonce
#define server_prepare_credentials we_juice_prepare_credentials
#define server_dispatch_stun we_juice_dispatch_stun
#define server_answer_stun_binding we_juice_answer_stun_binding
#define server_answer_stun_error we_juice_answer_stun_error
#define server_process_stun_binding we_juice_process_stun_binding
#define server_process_turn_allocate we_juice_process_turn_allocate
#define server_process_turn_create_permission we_juice_process_turn_create_permission
#define server_process_turn_channel_bind we_juice_process_turn_channel_bind
#define server_process_turn_send we_juice_process_turn_send
#define server_process_channel_data we_juice_process_channel_data

#include "ServerAdapter.h"
#include "server.h"
#include "udp.h"
#include <string.h>

// libjuice runs all these callbacks on one thread with server->mutex held.
// Port indexes store slot+1. Slots never move because grants cannot grow the
// allocation table. A recycled slot must match the reverse index as well.
static struct {
    we_relay_status status;
    uint64_t deadline, last_refill, credit;
    uint32_t local_ip, external_ip, rate;
    uint16_t slot_by_port[65536], port_by_slot[WE_RELAY_CAPACITY];
    unsigned int batch, pending_payload;
    bool signed_request;
} node;

static uint64_t now_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    return (uint64_t)current_timestamp();
#endif
}

static int would_block(void) {
#ifdef _WIN32
    WSASetLastError(WSAEWOULDBLOCK);
#else
    errno = EAGAIN;
#endif
    return -1;
}

static server_turn_alloc_t *live_slot(juice_server_t *server, uint16_t port) {
    int index = (int)node.slot_by_port[port] - 1;
    if (index < 0 || index >= server->allocs_count || node.port_by_slot[index] != port)
        return NULL;
    server_turn_alloc_t *slot = &server->allocs[index];
    return slot->state == SERVER_TURN_ALLOC_FULL && slot->timestamp > current_timestamp()
        ? slot : NULL;
}

// A credential identifies one match. Even authenticated clients cannot send to
// arbitrary UDP endpoints, other matches, themselves, or unallocated ports.
static bool paired(juice_server_t *server, socket_t sock, const addr_record_t *other, uint32_t ip) {
    const struct sockaddr_in *address = (const struct sockaddr_in *)&other->addr;
    if (address->sin_family != AF_INET || address->sin_addr.s_addr != ip)
        return false;
    server_turn_alloc_t *remote = live_slot(server, ntohs(address->sin_port));
    if (!remote)
        return false;
    server_turn_alloc_t *local = live_slot(server, udp_get_port(sock));
    return local && local->sock == sock && local != remote && local->credentials == remote->credentials;
}

static int receive_packet(juice_server_t *server, socket_t sock, char *data, size_t size,
                          addr_record_t *src) {
    node.pending_payload = 0;
    // Yield to bookkeeping and control commands even under continuous ingress.
    if (sock == server->sock && ++node.batch > 64) {
        node.batch = 0;
        return would_block();
    }
    int n = udp_recvfrom(sock, data, size, src);
    if (n < 0) {
        if (sock == server->sock) {
            node.batch = 0;
            if (sockerrno != SEAGAIN && sockerrno != SEWOULDBLOCK)
                node.status.failed = 1;
        }
        return n;
    }
    if (now_ms() >= node.deadline)
        return would_block();
    if (sock == server->sock) {
        node.status.udp_in += (uint64_t)n;
    } else {
        if (!paired(server, sock, src, node.local_ip)) {
            ++node.status.policy_denied;
            return would_block();
        }
        // The only internal hop is between two sockets owned by this server.
        // Preserve the advertised address in TURN permissions and indications.
        ((struct sockaddr_in *)&src->addr)->sin_addr.s_addr = node.external_ip;
        node.pending_payload = (unsigned int)n;
    }
    return n;
}

static int send_packet(juice_server_t *server, socket_t sock, const char *data, size_t size,
                       const addr_record_t *dst) {
    const uint64_t now = now_ms();
    if (now >= node.deadline)
        return would_block();
    if (sock != server->sock) {
        if (!paired(server, sock, dst, node.external_ip)) {
            ++node.status.policy_denied;
            return would_block();
        }
        addr_record_t local = *dst;
        ((struct sockaddr_in *)&local.addr)->sin_addr.s_addr = node.local_ip;
        int n = udp_sendto(sock, data, size, &local);
        if (n > 0)
            node.status.forwarded += (uint64_t)n;
        return n;
    }

    // One second of burst credit, in thousandths of a byte. Include TURN
    // framing and STUN replies, exclude the same-host allocation-to-allocation hop.
    const uint64_t capacity = (uint64_t)node.rate * 1000;
    if (now > node.last_refill) {
        uint64_t elapsed = now - node.last_refill;
        node.credit += (elapsed < 1000 ? elapsed : 1000) * node.rate;
        if (node.credit > capacity)
            node.credit = capacity;
        node.last_refill = now;
    }
    if (node.credit < size * 1000) {
        ++node.status.rate_denied;
        return would_block();
    }
    int n = udp_sendto(sock, data, size, dst);
    if (n > 0) {
        node.credit -= (uint64_t)n * 1000;
        node.status.udp_out += (uint64_t)n;
        node.status.delivered += node.pending_payload;
    }
    return n;
}

static int read_request(juice_server_t *server, const addr_record_t *src, void *data,
                        size_t size, stun_message_t *msg) {
    int result = stun_read(data, size, msg);
    if (result < 0)
        return result;
    node.signed_request = msg->has_integrity;
    if (node.status.draining && msg->msg_class == STUN_CLASS_REQUEST &&
        msg->msg_method == STUN_METHOD_ALLOCATE) {
        ++node.status.drain_denied;
        server_answer_stun_error(server, msg->transaction_id, src, STUN_METHOD_ALLOCATE, 508, NULL);
        return -1;
    }
    return result;
}

static int write_response(juice_server_t *server, void *data, size_t size,
                          const stun_message_t *msg, const char *password) {
    if (msg->msg_class == STUN_CLASS_RESP_ERROR) {
        if (msg->error_code == 401 && node.signed_request)
            ++node.status.auth_denied; // exclude the normal initial nonce challenge
        if (msg->error_code == 486)
            ++node.status.quota_denied;
    }
    if (msg->msg_class == STUN_CLASS_RESP_SUCCESS && msg->msg_method == STUN_METHOD_ALLOCATE &&
        msg->lifetime) {
        const uint16_t port = addr_get_port((const struct sockaddr *)&msg->relayed.addr);
        for (int i = 0; i < server->allocs_count; ++i) {
            const server_turn_alloc_t *slot = &server->allocs[i];
            if (slot->state == SERVER_TURN_ALLOC_FULL &&
                addr_record_is_equal(&slot->record, &msg->mapped, true) && udp_get_port(slot->sock) == port) {
                node.port_by_slot[i] = port;
                node.slot_by_port[port] = (uint16_t)(i + 1);
                break;
            }
        }
    }
    return stun_write(data, size, msg, password);
}

// Keep libjuice in charge of STUN parsing, authentication, allocation, channel
// binding and permissions. No proxy socket sits between the client and STUN.
#define udp_recvfrom(sock, buf, len, src) receive_packet(server, sock, buf, len, src)
#define udp_sendto(sock, buf, len, dst) send_packet(server, sock, buf, len, dst)
#define stun_read(buf, len, msg) read_request(server, src, buf, len, msg)
#define stun_write(buf, len, msg, pwd) write_response(server, buf, len, msg, pwd)
#include "server.c"
#undef udp_recvfrom
#undef udp_sendto
#undef stun_read
#undef stun_write

juice_server_t *we_relay_open(const juice_server_config_t *config, uint32_t local_ip,
                              uint32_t external_ip, uint32_t rate, uint32_t lifetime_ms) {
    if (config->max_allocations < 1 || config->max_allocations > WE_RELAY_CAPACITY ||
        config->credentials_count != 1 || config->credentials->allocations_quota <= 0 ||
        config->credentials->allocations_quota > config->max_allocations)
        return NULL;
    memset(&node, 0, sizeof(node));
    node.status.grants = 1;
    node.local_ip = local_ip;
    node.external_ip = external_ip;
    node.rate = rate;
    node.credit = (uint64_t)rate * 1000;
    node.last_refill = now_ms();
    node.deadline = node.last_refill + lifetime_ms;
    return server_create(config);
}

uint16_t we_relay_port(juice_server_t *server) {
    return server_get_port(server);
}

int we_relay_grant(juice_server_t *server, const juice_server_credentials_t *credentials) {
    int result = -1;
    mutex_lock(&server->mutex);
    if (node.status.draining || now_ms() >= node.deadline || node.status.grants >= server->allocs_count ||
        credentials->allocations_quota < 1 || credentials->allocations_quota > server->allocs_count)
        goto done;
    for (juice_credentials_list_t *entry = server->credentials; entry; entry = entry->next)
        if (strcmp(entry->credentials.username, credentials->username) == 0)
            goto done;
    // A libjuice allocation holds a pointer to its credential until deletion.
    // Timed credential removal may free that pointer first. Never expire an
    // entry in isolation. The node deadline applies to every new grant as well.
    result = server_add_credentials(server, credentials, 0);
    if (result == 0)
        ++node.status.grants;
done:
    mutex_unlock(&server->mutex);
    return result;
}

void we_relay_drain(juice_server_t *server, uint32_t grace_ms) {
    mutex_lock(&server->mutex);
    node.status.draining = 1;
    const uint64_t until = now_ms() + grace_ms;
    if (until < node.deadline)
        node.deadline = until;
    mutex_unlock(&server->mutex);
}

we_relay_status we_relay_snapshot(juice_server_t *server) {
    mutex_lock(&server->mutex);
    we_relay_status result = node.status;
    const uint64_t now = now_ms();
    result.remaining_ms = now < node.deadline ? node.deadline - now : 0;
    for (int i = 0; i < server->allocs_count; ++i)
        if (server->allocs[i].state == SERVER_TURN_ALLOC_FULL)
            ++result.active;
    mutex_unlock(&server->mutex);
    return result;
}

void we_relay_close(juice_server_t *server) {
    server_destroy(server);
}
