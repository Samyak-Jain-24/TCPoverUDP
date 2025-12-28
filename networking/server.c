#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <openssl/md5.h>
#include <stdarg.h>
#include "sham.h"

FILE* log_file = NULL;
int chat_mode = 0;
int server_running = 1;
volatile int server_shutdown = 0;

void log_event(const char* format, ...) {
    if (!log_file || !getenv("RUDP_LOG")) return;
    
    char time_buffer[30];
    struct timeval tv;
    time_t curtime;
    
    gettimeofday(&tv, NULL);
    curtime = tv.tv_sec;
    
    strftime(time_buffer, 30, "%Y-%m-%d %H:%M:%S", localtime(&curtime));
    
    fprintf(log_file, "[%s.%06ld] [LOG] ", time_buffer, tv.tv_usec);
    
    va_list args;
    va_start(args, format);
    vfprintf(log_file, format, args);
    va_end(args);
    
    fprintf(log_file, "\n");
    fflush(log_file);
}

void init_connection(struct connection* conn, int sockfd, double loss_rate) {
    memset(conn, 0, sizeof(struct connection));
    conn->sockfd = sockfd;
    conn->state = STATE_LISTEN;
    conn->loss_rate = loss_rate;
    conn->recv_window = BUFFER_SIZE;
    conn->send_window = BUFFER_SIZE; // Initialize send window
    conn->send_seq = rand() % 10000;
    conn->recv_seq = 0;
    conn->send_base = conn->send_seq;
    conn->recv_base = 0;
    conn->window_start = 0;
    conn->window_size = 0;
    conn->recv_buffer_size = 0;
}

int should_drop_packet(double loss_rate) {
    if (loss_rate <= 0.0) return 0;
    return (rand() / (double)RAND_MAX) < loss_rate;
}

void packet_to_network(struct sham_packet* packet) {
    packet->header.seq_num = htonl(packet->header.seq_num);
    packet->header.ack_num = htonl(packet->header.ack_num);
    packet->header.flags = htons(packet->header.flags);
    packet->header.window_size = htons(packet->header.window_size);
}

void packet_from_network(struct sham_packet* packet) {
    packet->header.seq_num = ntohl(packet->header.seq_num);
    packet->header.ack_num = ntohl(packet->header.ack_num);
    packet->header.flags = ntohs(packet->header.flags);
    packet->header.window_size = ntohs(packet->header.window_size);
}

int create_packet(struct sham_packet* packet, uint32_t seq, uint32_t ack, 
                  uint16_t flags, uint16_t window, const char* data, size_t data_len) {
    memset(packet, 0, sizeof(struct sham_packet));
    packet->header.seq_num = seq;
    packet->header.ack_num = ack;
    packet->header.flags = flags;
    packet->header.window_size = window;
    
    if (data && data_len > 0) {
        if (data_len > MAX_DATA_SIZE) data_len = MAX_DATA_SIZE;
        memcpy(packet->data, data, data_len);
        packet->data_len = data_len;
    } else {
        packet->data_len = 0;
    }
    
    return 0;
}

int send_packet(struct connection* conn, struct sham_packet* packet) {
    // Simulate packet loss for outgoing data packets (not control packets)
    if ((packet->header.flags & (SHAM_SYN | SHAM_FIN | SHAM_ACK)) == 0 && packet->data_len > 0) {
        if (should_drop_packet(conn->loss_rate)) {
            log_event("DROP DATA SEQ=%u", packet->header.seq_num);
            // Send a special drop notification packet to inform the receiver
            struct sham_packet drop_notify;
            create_packet(&drop_notify, packet->header.seq_num, 0, 0x8000, 0, NULL, 0); // Use 0x8000 as DROP flag
            struct sham_packet net_drop = drop_notify;
            packet_to_network(&net_drop);
            sendto(conn->sockfd, &net_drop, sizeof(struct sham_header), 0,
                   (struct sockaddr*)&conn->peer_addr, conn->peer_len);
            return 0; // Simulate packet being lost before sending
        }
    }
    
    struct sham_packet net_packet = *packet;
    packet_to_network(&net_packet);
    
    size_t total_size = sizeof(struct sham_header) + packet->data_len;
        
    ssize_t sent = sendto(conn->sockfd, &net_packet, total_size, 0,
                         (struct sockaddr*)&conn->peer_addr, conn->peer_len);
    
    if (sent < 0) {
        perror("sendto");
        return -1;
    }
    
    return 0;
}

int receive_packet(struct connection* conn, struct sham_packet* packet) {
    socklen_t addr_len = sizeof(conn->peer_addr);
    
    ssize_t received = recvfrom(conn->sockfd, packet, sizeof(struct sham_packet), 0,
                               (struct sockaddr*)&conn->peer_addr, &addr_len);
    
    if (received < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0; // No data available
        }
        perror("recvfrom");
        return -1;
    }
    
    conn->peer_len = addr_len;
    packet_from_network(packet);
    
    ssize_t header_size = sizeof(struct sham_header);
    if (received < header_size) {
        packet->data_len = 0;
    } else {
        packet->data_len = received - header_size;
        // Validate packet data length
        if (packet->data_len > 1024) packet->data_len = 0;
    }
    
    // Check if this is a drop notification packet
    if (packet->header.flags == 0x8000) {
        log_event("DROP DATA SEQ=%u", packet->header.seq_num);
        return 0; // Don't process drop notification as regular packet
    }
    
    return 1;
}

void start_timer(struct connection* conn, uint32_t seq_num) {
    for (int i = 0; i < MAX_WINDOW_SIZE; i++) {
        if (!conn->timers[i].active) {
            conn->timers[i].seq_num = seq_num;
            gettimeofday(&conn->timers[i].start_time, NULL);
            conn->timers[i].active = 1;
            break;
        }
    }
}

void stop_timer(struct connection* conn, uint32_t seq_num) {
    for (int i = 0; i < MAX_WINDOW_SIZE; i++) {
        if (conn->timers[i].active && conn->timers[i].seq_num == seq_num) {
            conn->timers[i].active = 0;
            break;
        }
    }
}

/* Scans active timers to trigger retransmission for unacknowledged packets */
int check_timeouts(struct connection* conn) {
    struct timeval now;
    gettimeofday(&now, NULL);
    
    for (int i = 0; i < MAX_WINDOW_SIZE; i++) {
        if (conn->timers[i].active) {
            long elapsed = (now.tv_sec - conn->timers[i].start_time.tv_sec) * 1000 +
                          (now.tv_usec - conn->timers[i].start_time.tv_usec) / 1000;
            
            if (elapsed >= TIMEOUT_MS) {
                log_event("TIMEOUT SEQ=%u", conn->timers[i].seq_num);
                
                // Find and retransmit the packet
                for (int j = 0; j < conn->window_size; j++) {
                    int idx = (conn->window_start + j) % MAX_WINDOW_SIZE;
                    if (conn->window[idx].header.seq_num == conn->timers[i].seq_num) {
                        log_event("RETX DATA SEQ=%u LEN=%zu", 
                                conn->window[idx].header.seq_num, conn->window[idx].data_len);
                        send_packet(conn, &conn->window[idx]);
                        
                        // Restart timer
                        gettimeofday(&conn->timers[i].start_time, NULL);
                        break;
                    }
                }
                return 1;
            }
        }
    }
    return 0;
}

int select_with_timeout(int sockfd, int timeout_ms) {
    fd_set readfds;
    struct timeval timeout;
    
    FD_ZERO(&readfds);
    FD_SET(sockfd, &readfds);
    if (chat_mode) {
        FD_SET(STDIN_FILENO, &readfds);
    }
    
    timeout.tv_sec = timeout_ms / 1000;
    timeout.tv_usec = (timeout_ms % 1000) * 1000;
    
    int max_fd = chat_mode ? (sockfd > STDIN_FILENO ? sockfd : STDIN_FILENO) : sockfd;
    return select(max_fd + 1, &readfds, NULL, NULL, &timeout);
}

void calculate_md5(const char* filename) {
    FILE* file = fopen(filename, "rb");
    if (!file) {
        perror("fopen for MD5");
        return;
    }
    
    MD5_CTX md5_ctx;
    MD5_Init(&md5_ctx);
    
    unsigned char buffer[4096];
    size_t bytes;
    
    while ((bytes = fread(buffer, 1, sizeof(buffer), file)) > 0) {
        MD5_Update(&md5_ctx, buffer, bytes);
    }
    
    unsigned char digest[MD5_DIGEST_LENGTH];
    MD5_Final(digest, &md5_ctx);
    
    printf("MD5: ");
    for (int i = 0; i < MD5_DIGEST_LENGTH; i++) {
        printf("%02x", digest[i]);
    }
    printf("\n");
    
    fclose(file);
}

int handle_handshake(struct connection* conn) {
    struct sham_packet packet;
    fd_set readfds;
    
    // We already received the SYN in main loop, so process it
    // The SYN was already processed to get here, so recv_seq should be set
    conn->state = STATE_SYN_RECEIVED;
    
    // Send SYN-ACK
    create_packet(&packet, conn->send_seq, conn->recv_seq, 
                  SHAM_SYN | SHAM_ACK, conn->recv_window, NULL, 0);
    log_event("SND SYN-ACK SEQ=%u ACK=%u", packet.header.seq_num, packet.header.ack_num);
    send_packet(conn, &packet);
    conn->send_seq++;
    
    // Wait for ACK
    while (1) {
        FD_ZERO(&readfds);
        FD_SET(conn->sockfd, &readfds);
        
        struct timeval timeout = {5, 0}; // 5 second timeout
        int result = select(conn->sockfd + 1, &readfds, NULL, NULL, &timeout);
        if (result <= 0) {
            // Timeout or error - resend SYN-ACK
            conn->send_seq--;
            create_packet(&packet, conn->send_seq, conn->recv_seq, 
                          SHAM_SYN | SHAM_ACK, conn->recv_window, NULL, 0);
            send_packet(conn, &packet);
            conn->send_seq++;
            continue;
        }
        
        if (FD_ISSET(conn->sockfd, &readfds)) {
            if (receive_packet(conn, &packet) > 0) {
                if ((packet.header.flags & SHAM_ACK) && 
                    packet.header.ack_num == conn->send_seq) {
                    log_event("RCV ACK FOR SYN");
                    conn->state = STATE_ESTABLISHED;
                    conn->send_base = conn->send_seq;
                    return 0;
                }
            }
        }
    }
    
    return -1;
}

int handle_file_transfer_with_filename(struct connection* conn, char* output_filename) {
    struct sham_packet filename_packet, ack_packet;
    fd_set readfds;
    FILE* file = NULL;
    
    printf("Waiting for filename packet...\n");
    
    // First, receive the filename packet
    int filename_received = 0;
    while (conn->state == STATE_ESTABLISHED && !filename_received) {
        FD_ZERO(&readfds);
        FD_SET(conn->sockfd, &readfds);
        
        struct timeval timeout = {1, 0}; // 1 second timeout
        int result = select(conn->sockfd + 1, &readfds, NULL, NULL, &timeout);
        if (result < 0) break;
        
        if (result > 0 && FD_ISSET(conn->sockfd, &readfds)) {
            if (receive_packet(conn, &filename_packet) > 0) {
                // Send ACK for filename packet
                create_packet(&ack_packet, conn->send_seq++, filename_packet.header.seq_num + filename_packet.data_len,
                             SHAM_ACK, conn->recv_window, NULL, 0);
                send_packet(conn, &ack_packet);
                
                // Extract the filename
                strncpy(output_filename, filename_packet.data, MAX_DATA_SIZE - 1);
                output_filename[MAX_DATA_SIZE - 1] = '\0';
                
                printf("Receiving file as: %s\n", output_filename);
                
                // Open the file with the specified name
                file = fopen(output_filename, "wb");
                if (!file) {
                    perror("fopen");
                    return -1;
                }
                
                filename_received = 1;
                conn->recv_seq = filename_packet.header.seq_num + filename_packet.data_len; // Update expected sequence
            }
        }
    }
    
    if (!filename_received || !file) {
        printf("Failed to receive filename or open file\n");
        return -1;
    }
    
    printf("Filename received, now receiving file content...\n");
    
    // Receive buffer for out-of-order packets
    struct sham_packet recv_buffer[MAX_WINDOW_SIZE];
    int recv_buffer_used[MAX_WINDOW_SIZE] = {0};
    
    // Continue with the rest of the file transfer logic
    struct sham_packet packet;
    
    while (conn->state == STATE_ESTABLISHED) {
        FD_ZERO(&readfds);
        FD_SET(conn->sockfd, &readfds);
        
        struct timeval timeout = {0, 100000}; // 100ms timeout
        int result = select(conn->sockfd + 1, &readfds, NULL, NULL, &timeout);
        if (result < 0) break;
        
        if (result > 0 && FD_ISSET(conn->sockfd, &readfds)) {
            if (receive_packet(conn, &packet) > 0) {
                struct sham_packet ack_packet; // Declare here for use in this scope
                
                if (packet.header.flags & SHAM_FIN) {
                    log_event("RCV FIN SEQ=%u", packet.header.seq_num);
                    
                    // Send ACK for FIN
                    create_packet(&ack_packet, conn->send_seq, packet.header.seq_num + 1,
                                 SHAM_ACK, conn->recv_window, NULL, 0);
                    log_event("SND ACK FOR FIN");
                    send_packet(conn, &ack_packet);
                    
                    // Send our FIN
                    create_packet(&ack_packet, conn->send_seq, packet.header.seq_num + 1,
                                 SHAM_FIN, conn->recv_window, NULL, 0);
                    log_event("SND FIN SEQ=%u", ack_packet.header.seq_num);
                    send_packet(conn, &ack_packet);
                    conn->send_seq++;
                    
                    // Wait for final ACK
                    while (1) {
                        FD_ZERO(&readfds);
                        FD_SET(conn->sockfd, &readfds);
                        struct timeval ack_timeout = {1, 0};
                        
                        if (select(conn->sockfd + 1, &readfds, NULL, NULL, &ack_timeout) > 0) {
                            if (FD_ISSET(conn->sockfd, &readfds)) {
                                if (receive_packet(conn, &packet) > 0) {
                                    if ((packet.header.flags & SHAM_ACK) && 
                                        packet.header.ack_num == conn->send_seq) {
                                        log_event("RCV ACK=%u", packet.header.ack_num);
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    break;
                }
                
                if (packet.data_len > 0) {
                    log_event("RCV DATA SEQ=%u LEN=%zu", packet.header.seq_num, packet.data_len);
                    
                    if (packet.header.seq_num == conn->recv_seq) {
                        // In-order packet
                        fwrite(packet.data, 1, packet.data_len, file);
                        conn->recv_seq += packet.data_len;
                        
                        // Check if we can deliver buffered packets
                        int delivered = 1;
                        while (delivered) {
                            delivered = 0;
                            for (int i = 0; i < MAX_WINDOW_SIZE; i++) {
                                if (recv_buffer_used[i] && recv_buffer[i].header.seq_num == conn->recv_seq) {
                                    fwrite(recv_buffer[i].data, 1, recv_buffer[i].data_len, file);
                                    conn->recv_seq += recv_buffer[i].data_len;
                                    recv_buffer_used[i] = 0;
                                    delivered = 1;
                                    break;
                                }
                            }
                        }
                        
                        // Send ACK
                        create_packet(&ack_packet, conn->send_seq, conn->recv_seq,
                                     SHAM_ACK, conn->recv_window, NULL, 0);
                        log_event("SND ACK=%u WIN=%u", ack_packet.header.ack_num, ack_packet.header.window_size);
                        send_packet(conn, &ack_packet);
                    } else if (packet.header.seq_num > conn->recv_seq) {
                        // Out-of-order packet - buffer it
                        int buffer_slot = -1;
                        for (int i = 0; i < MAX_WINDOW_SIZE; i++) {
                            if (!recv_buffer_used[i]) {
                                buffer_slot = i;
                                break;
                            }
                        }
                        
                        if (buffer_slot >= 0) {
                            recv_buffer[buffer_slot] = packet;
                            recv_buffer_used[buffer_slot] = 1;
                        }
                        
                        // Send duplicate ACK
                        create_packet(&ack_packet, conn->send_seq, conn->recv_seq,
                                     SHAM_ACK, conn->recv_window, NULL, 0);
                        log_event("SND ACK=%u WIN=%u", ack_packet.header.ack_num, ack_packet.header.window_size);
                        send_packet(conn, &ack_packet);
                    } else {
                        // Duplicate packet - send ACK
                        create_packet(&ack_packet, conn->send_seq, conn->recv_seq,
                                     SHAM_ACK, conn->recv_window, NULL, 0);
                        log_event("SND ACK=%u WIN=%u", ack_packet.header.ack_num, ack_packet.header.window_size);
                        send_packet(conn, &ack_packet);
                    }
                }
            }
        }
    }
    
    fclose(file);
    return 0;
}

/* Manages graceful teardown of connection exchanging FIN and ACK flags */
int handle_termination(struct connection* conn, int initiated_by_us) {
    struct sham_packet packet;
    fd_set readfds;
    
    if (initiated_by_us) {
        // We initiated FIN, now wait for ACK and FIN from other side
        int fin_acked = 0, fin_received = 0;
        
        while (!fin_acked || !fin_received) {
            FD_ZERO(&readfds);
            FD_SET(conn->sockfd, &readfds);
            
            struct timeval timeout = {5, 0}; // 5 second timeout
            int result = select(conn->sockfd + 1, &readfds, NULL, NULL, &timeout);
            
            if (result <= 0) {
                // Timeout or error
                return -1;
            }
            
            if (FD_ISSET(conn->sockfd, &readfds)) {
                if (receive_packet(conn, &packet) > 0) {
                    if ((packet.header.flags & SHAM_ACK) && !fin_acked) {
                        log_event("RCV ACK FOR FIN");
                        fin_acked = 1;
                    }
                    if ((packet.header.flags & SHAM_FIN) && !fin_received) {
                        log_event("RCV FIN SEQ=%u", packet.header.seq_num);
                        fin_received = 1;
                        
                        // Send final ACK
                        create_packet(&packet, conn->send_seq, packet.header.seq_num + 1,
                                     SHAM_ACK, conn->recv_window, NULL, 0);
                        log_event("SND ACK=%u", packet.header.ack_num);
                        send_packet(conn, &packet);
                    }
                }
            }
        }
    } else {
        // Other side initiated FIN, we already logged RCV FIN
        // Send ACK for received FIN
        create_packet(&packet, conn->send_seq, conn->recv_seq + 1,
                     SHAM_ACK, conn->recv_window, NULL, 0);
        log_event("SND ACK FOR FIN");
        send_packet(conn, &packet);
        
        // Send our FIN
        create_packet(&packet, conn->send_seq, conn->recv_seq + 1,
                     SHAM_FIN, conn->recv_window, NULL, 0);
        log_event("SND FIN SEQ=%u", packet.header.seq_num);
        send_packet(conn, &packet);
        conn->send_seq++;
        
        // Wait for final ACK
        while (1) {
            FD_ZERO(&readfds);
            FD_SET(conn->sockfd, &readfds);
            
            struct timeval timeout = {5, 0}; // 5 second timeout
            int result = select(conn->sockfd + 1, &readfds, NULL, NULL, &timeout);
            
            if (result <= 0) {
                // Timeout or error
                break;
            }
            
            if (FD_ISSET(conn->sockfd, &readfds)) {
                if (receive_packet(conn, &packet) > 0) {
                    if (packet.header.flags & SHAM_ACK) {
                        log_event("RCV ACK=%u", packet.header.ack_num);
                        break;
                    }
                }
            }
        }
    }
    
    return 0;
}

int handle_chat_mode(struct connection* conn) {
    struct sham_packet packet, send_packet_data;
    char input_buffer[MAX_DATA_SIZE];
    fd_set readfds;
    
    printf("Chat mode started. Type /quit to exit.\n");
    
    while (conn->state == STATE_ESTABLISHED && server_running) {
        FD_ZERO(&readfds);
        FD_SET(conn->sockfd, &readfds);
        FD_SET(STDIN_FILENO, &readfds);
        
        struct timeval timeout = {0, 100000}; // 100ms timeout
        int result = select(conn->sockfd + 1, &readfds, NULL, NULL, &timeout);
        
        if (result < 0) {
            if (errno == EINTR) continue;
            break;
        }
        
        // Check for timeouts and retransmit
        check_timeouts(conn);
        
        if (result > 0) {
            // Check for network data
            if (FD_ISSET(conn->sockfd, &readfds)) {
                if (receive_packet(conn, &packet) > 0) {
                    if (packet.header.flags & SHAM_FIN) {
                        log_event("RCV FIN SEQ=%u", packet.header.seq_num);
                        conn->recv_seq = packet.header.seq_num;
                        handle_termination(conn, 0); // We didn't initiate
                        break;
                    }
                    
                    if (packet.header.flags & SHAM_ACK) {
                        log_event("RCV ACK=%u WIN=%u", packet.header.ack_num, packet.header.window_size);
                        
                        // Update sliding window based on ACK
                        while (conn->window_size > 0 && 
                               conn->window[conn->window_start].header.seq_num < packet.header.ack_num) {
                            stop_timer(conn, conn->window[conn->window_start].header.seq_num);
                            conn->window_start = (conn->window_start + 1) % MAX_WINDOW_SIZE;
                            conn->window_size--;
                            conn->send_base = packet.header.ack_num;
                        }
                        
                        // Update flow control window
                        conn->send_window = packet.header.window_size;
                        if (packet.header.window_size != conn->recv_window) {
                            log_event("FLOW WIN UPDATE=%u", packet.header.window_size);
                        }
                    }
                    
                    if (packet.data_len > 0) {
                        log_event("RCV DATA SEQ=%u LEN=%zu", packet.header.seq_num, packet.data_len);
                        
                        if (packet.header.seq_num == conn->recv_seq) {
                            // In-order packet
                            printf("Client: %.*s\n", (int)packet.data_len, packet.data);
                            conn->recv_seq += packet.data_len;
                        }
                        
                        // Send ACK (regardless of order)
                        struct sham_packet ack_packet;
                        create_packet(&ack_packet, conn->send_seq, conn->recv_seq,
                                     SHAM_ACK, conn->recv_window, NULL, 0);
                        log_event("SND ACK=%u WIN=%u", ack_packet.header.ack_num, ack_packet.header.window_size);
                        send_packet(conn, &ack_packet);
                    }
                }
            }
            
            // Check for stdin input
            if (FD_ISSET(STDIN_FILENO, &readfds)) {
                if (fgets(input_buffer, sizeof(input_buffer), stdin)) {
                    // Remove newline
                    size_t len = strlen(input_buffer);
                    if (len > 0 && input_buffer[len-1] == '\n') {
                        input_buffer[len-1] = '\0';
                        len--;
                    }
                    
                    if (strcmp(input_buffer, "/quit") == 0) {
                        // Send FIN
                        create_packet(&send_packet_data, conn->send_seq, conn->recv_seq,
                                     SHAM_FIN, conn->recv_window, NULL, 0);
                        log_event("SND FIN SEQ=%u", send_packet_data.header.seq_num);
                        send_packet(conn, &send_packet_data);
                        conn->send_seq++;
                        handle_termination(conn, 1); // We initiated
                        break;
                    }
                    
                    // Check if we can send (flow control and sliding window)
                    if (len > 0 && conn->window_size < MAX_WINDOW_SIZE && 
                        (conn->send_seq - conn->send_base + len) <= conn->send_window) {
                        
                        // Send chat message
                        create_packet(&send_packet_data, conn->send_seq, conn->recv_seq,
                                     0, conn->recv_window, input_buffer, len);
                        log_event("SND DATA SEQ=%u LEN=%zu", send_packet_data.header.seq_num, len);
                        send_packet(conn, &send_packet_data);
                        
                        // Add to sliding window
                        int idx = (conn->window_start + conn->window_size) % MAX_WINDOW_SIZE;
                        conn->window[idx] = send_packet_data;
                        start_timer(conn, conn->send_seq);
                        conn->window_size++;
                        conn->send_seq += len;
                    } else if (len > 0) {
                        printf("Cannot send: window full or flow control limit reached\n");
                    }
                }
            }
        }
    }
    
    return 0;
}

void signal_handler(int sig) {
    server_running = 0;
    server_shutdown = 1;
    printf("\nServer shutting down gracefully...\n");
}

int main(int argc, char* argv[]) {
    if (argc < 2 || argc > 4) {
        fprintf(stderr, "Usage: %s <port> [--chat] [loss_rate]\n", argv[0]);
        exit(1);
    }
    
    int port = atoi(argv[1]);
    double loss_rate = 0.0;
    
    // Parse arguments
    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--chat") == 0) {
            chat_mode = 1;
        } else {
            loss_rate = atof(argv[i]);
        }
    }
    
    // Initialize logging
    if (getenv("RUDP_LOG")) {
        log_file = fopen("server_log.txt", "w");
        if (!log_file) {
            perror("fopen log file");
            exit(1);
        }
    }
    
    // Initialize random seed
    srand(time(NULL));
    
    // Set up signal handling
    signal(SIGINT, signal_handler);
    signal(SIGTERM, signal_handler);
    
    // Create socket
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket");
        exit(1);
    }
    
    // Set socket to non-blocking
    int flags = fcntl(sockfd, F_GETFL, 0);
    fcntl(sockfd, F_SETFL, flags | O_NONBLOCK);
    
    // Bind socket
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(port);
    
    if (bind(sockfd, (struct sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        perror("bind");
        close(sockfd);
        exit(1);
    }
    
    printf("Server listening on port %d...\n", port);
    
    // Main server loop - wait for incoming connections
    while (!server_shutdown) {
        struct connection conn;
        init_connection(&conn, sockfd, loss_rate);
        char received_filename[MAX_DATA_SIZE] = {0};
        
        // Wait for incoming SYN packet to start handshake
        struct sham_packet packet;
        fd_set readfds;
        
        while (!server_shutdown) {
            FD_ZERO(&readfds);
            FD_SET(sockfd, &readfds);
            
            struct timeval timeout = {1, 0}; // 1 second timeout
            int result = select(sockfd + 1, &readfds, NULL, NULL, &timeout);
            
            if (result < 0) {
                if (errno == EINTR) continue; // Interrupted by signal
                perror("select");
                break;
            }
            
            if (result == 0) continue; // Timeout, check for shutdown
            
            if (FD_ISSET(sockfd, &readfds)) {
                if (receive_packet(&conn, &packet) > 0) {
                    if (packet.header.flags & SHAM_SYN) {
                        // Got SYN, set up connection state
                        log_event("RCV SYN SEQ=%u", packet.header.seq_num);
                        conn.recv_seq = packet.header.seq_num + 1;
                        conn.recv_base = conn.recv_seq;
                        break;
                    }
                }
            }
        }
        
        if (server_shutdown) break;
        
        // Handle handshake
        if (handle_handshake(&conn) < 0) {
            fprintf(stderr, "Handshake failed\n");
            continue; // Try next connection
        }
        
        // Handle data transfer based on mode
        if (chat_mode) {
            handle_chat_mode(&conn);
            // In chat mode, exit after connection ends
            printf("Chat session ended. Server exiting.\n");
            break;
        } else {
            if (handle_file_transfer_with_filename(&conn, received_filename) == 0) {
                calculate_md5(received_filename);
            }
            // In file transfer mode, also exit after connection ends
            printf("File transfer completed. Server exiting.\n");
            break;
        }
        
        // Connection finished, wait for next client
        printf("Connection completed, waiting for next client...\n");
    }
    
    close(sockfd);
    if (log_file) fclose(log_file);
    
    return 0;
}
