

#include <arpa/inet.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <unistd.h>
#include <stdbool.h>

double get_time_s() {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1000000.0;
}

int main(void) {
    int in_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in in_addr = {0};
    in_addr.sin_family = AF_INET;
    in_addr.sin_port = htons(47002);
    in_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    bind(in_fd, (struct sockaddr *)&in_addr, sizeof(in_addr));

    int out_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in player = {0};
    player.sin_family = AF_INET;
    player.sin_port = htons(47020);
    player.sin_addr.s_addr = inet_addr("127.0.0.1");

    int nack_fd = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in nack_addr = {0};
    nack_addr.sin_family = AF_INET;
    nack_addr.sin_port = htons(47003);
    nack_addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    // Environment constraints for Jitter Buffer Playout
    double t0 = atof(getenv("T0"));
    double delay_s = atof(getenv("DELAY_MS")) / 1000.0;

    // Jitter Buffer (stores up to ~1300 seconds of flags, easily fits in RAM)
    bool has_frame[65536] = {false};
    unsigned char frame_data[65536][160];

    int64_t highest_rx_seq = -1;
    uint32_t expected_play_seq = 0;

    for (;;) {
        double now = get_time_s();
        double play_time = t0 + delay_s + (expected_play_seq * 0.020);
        double wait_time = play_time - now;

        // 1. Playout Deadline Reached!
        if (wait_time <= 0.0) {
            int buf_idx = expected_play_seq % 65536;
            
            if (has_frame[buf_idx]) {
                unsigned char out_buf[164];
                uint32_t net_seq32 = htonl(expected_play_seq);
                memcpy(out_buf, &net_seq32, 4);
                memcpy(out_buf + 4, frame_data[buf_idx], 160);
                sendto(out_fd, out_buf, 164, 0, (struct sockaddr *)&player, sizeof(player));
                has_frame[buf_idx] = false; // clear after play
            }
            expected_play_seq++;
            continue; // Re-evaluate immediately in case we fell behind
        }

        // 2. Wait for incoming packets with strict timeout
        struct timeval tv;
        tv.tv_sec = (long)wait_time;
        tv.tv_usec = (long)((wait_time - tv.tv_sec) * 1000000.0);

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(in_fd, &readfds);

        int ret = select(in_fd + 1, &readfds, NULL, NULL, &tv);

        // 3. Process Incoming Packets
        if (ret > 0 && FD_ISSET(in_fd, &readfds)) {
            unsigned char buf[2048];
            ssize_t n = recvfrom(in_fd, buf, sizeof(buf), 0, NULL, NULL);
            if (n < 162) continue;

            uint16_t net_seq;
            memcpy(&net_seq, buf, 2);
            uint16_t short_seq = ntohs(net_seq);

            // Robust Unwrapper
            int64_t seq;
            if (highest_rx_seq < 32768) {
                seq = short_seq;
            } else {
                int64_t expected = highest_rx_seq + 1;
                int32_t diff = (int32_t)short_seq - (int32_t)(expected & 0xFFFF);
                if (diff < -32768) diff += 65536;
                else if (diff > 32768) diff -= 65536;
                seq = expected + diff;
            }

            if (seq < 0 || seq < expected_play_seq) continue; // Drop late/garbage packets

            // Buffer the frame
            int buf_idx = seq % 65536;
            has_frame[buf_idx] = true;
            memcpy(frame_data[buf_idx], buf + 2, 160);

            // NACK generation for detected gaps
            if (seq > highest_rx_seq) {
                for (int64_t i = highest_rx_seq + 1; i < seq; i++) {
                    if (i >= expected_play_seq) { 
                        uint32_t nack_net = htonl((uint32_t)i);
                        sendto(nack_fd, &nack_net, 4, 0, (struct sockaddr *)&nack_addr, sizeof(nack_addr));
                    }
                }
                highest_rx_seq = seq;
            }
        }
    }
    return 0;
}