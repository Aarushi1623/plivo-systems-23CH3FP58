

#include <arpa/inet.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <unistd.h>

int main(void) {
    // 1. Source Input (from harness)
    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in in_addr = {0};
    in_addr.sin_family = AF_INET;
    in_addr.sin_port = htons(47010);
    in_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    bind(in_fd, (struct sockaddr *)&in_addr, sizeof(in_addr));

    // 2. Feedback Input (NACKs from receiver via relay)
    int nack_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in nack_addr = {0};
    nack_addr.sin_family = AF_INET;
    nack_addr.sin_port = htons(47004);
    nack_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    bind(nack_fd, (struct sockaddr *)&nack_addr, sizeof(nack_addr));

    // 3. Output to Relay
    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in relay = {0};
    relay.sin_family = AF_INET;
    relay.sin_port = htons(47001);
    relay.sin_addr.s_addr = inet_addr("127.0.0.1");

    unsigned char history[256][160];
    uint32_t seq_history[256];
    memset(seq_history, 0xFF, sizeof(seq_history));

    int max_fd = (in_fd > nack_fd) ? in_fd : nack_fd;

    for (;;) {
        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(in_fd, &readfds);
        FD_SET(nack_fd, &readfds);

        // Wait indefinitely for either a new frame or a NACK
        select(max_fd + 1, &readfds, NULL, NULL, NULL);

        // --- HANDLE FEEDBACK (NACK) ---
        if (FD_ISSET(nack_fd, &readfds)) {
            uint32_t nack_seq_net;
            ssize_t n = recvfrom(nack_fd, &nack_seq_net, 4, 0, NULL, NULL);
            if (n == 4) {
                uint32_t nack_seq = ntohl(nack_seq_net);
                int idx = nack_seq % 256;
                // If we still have it in our short history, retransmit
                if (seq_history[idx] == nack_seq) {
                    unsigned char out_buf[162];
                    uint16_t net_seq = htons((uint16_t)(nack_seq & 0xFFFF));
                    memcpy(out_buf, &net_seq, 2);
                    memcpy(out_buf + 2, history[idx], 160);
                    sendto(out_fd, out_buf, 162, 0, (struct sockaddr *)&relay, sizeof(relay));
                }
            }
        }

        // --- HANDLE NEW MEDIA ---
        if (FD_ISSET(in_fd, &readfds)) {
            unsigned char buf[2048];
            ssize_t n = recvfrom(in_fd, buf, sizeof(buf), 0, NULL, NULL);
            if (n < 164) continue;

            uint32_t seq;
            memcpy(&seq, buf, 4);
            seq = ntohl(seq);

            int hist_idx = seq % 256;
            memcpy(history[hist_idx], buf + 4, 160);
            seq_history[hist_idx] = seq;

            // Send Primary (162 bytes)
            unsigned char out_buf[162];
            uint16_t net_seq = htons((uint16_t)(seq & 0xFFFF));
            memcpy(out_buf, &net_seq, 2);
            memcpy(out_buf + 2, buf + 4, 160);
            sendto(out_fd, out_buf, 162, 0, (struct sockaddr *)&relay, sizeof(relay));

            // Send FEC: Offset by 4 to jump bursts. Throttle to stay under 2.0x cap.
            if (seq >= 4 && (seq % 12 != 0)) {
                uint32_t dup_seq = seq - 4;
                int dup_idx = dup_seq % 256;
                if (seq_history[dup_idx] == dup_seq) {
                    uint16_t dup_net_seq = htons((uint16_t)(dup_seq & 0xFFFF));
                    memcpy(out_buf, &dup_net_seq, 2);
                    memcpy(out_buf + 2, history[dup_idx], 160);
                    sendto(out_fd, out_buf, 162, 0, (struct sockaddr *)&relay, sizeof(relay));
                }
            }
        }
    }
    return 0;
}