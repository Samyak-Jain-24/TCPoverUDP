#ifndef SHAM_H
#define SHAM_H

#include <stdint.h>
#include <sys/time.h>
#include <netinet/in.h>

#define MAX_DATA_SIZE 1024
#define MAX_WINDOW_SIZE 10
#define TIMEOUT_MS 500
#define BUFFER_SIZE 8192

/* The base protocol header structure for all S.H.A.M. packets */
// S.H.A.M. Header Structure
struct sham_header {
    uint32_t seq_num;     // Sequence Number
    uint32_t ack_num;     // Acknowledgment Number
    uint16_t flags;       // Control flags (SYN, ACK, FIN)
    uint16_t window_size; // Advertised receiver window for flow control
};

// S.H.A.M. Packet Structure
struct sham_packet {
    struct sham_header header;
    char data[MAX_DATA_SIZE];
    size_t data_len;
};

// Flag definitions
#define SHAM_SYN 0x1
#define SHAM_ACK 0x2      // Cumulative acknowledgment flag
#define SHAM_FIN 0x4
#define SHAM_DROP 0x8000  // Drop notification flag

// Connection states
/* Defines the TCP-like state machine phases for connection tracking */
typedef enum {
    STATE_CLOSED,
    STATE_LISTEN,
    STATE_SYN_SENT,
    STATE_SYN_RECEIVED,
    STATE_ESTABLISHED,
    STATE_FIN_WAIT_1,
    STATE_FIN_WAIT_2,
    STATE_CLOSE_WAIT,
    STATE_CLOSING,
    STATE_LAST_ACK,
    STATE_TIME_WAIT
} connection_state_t;

// Timer structure for retransmission
struct timer_info {
    uint32_t seq_num;
    struct timeval start_time;
    int active;
};

// Connection structure
struct connection {
    int sockfd;
    struct sockaddr_in peer_addr;
    socklen_t peer_len;
    
    // Sequence numbers
    uint32_t send_seq;
    uint32_t recv_seq;
    uint32_t send_base;
    uint32_t recv_base;
    
    // Window management
    uint16_t send_window;
    uint16_t recv_window;
    
    // Sliding window - maintains in-flight packets for reliable transfer
    struct sham_packet window[MAX_WINDOW_SIZE];
    struct timer_info timers[MAX_WINDOW_SIZE];
    int window_start;
    int window_size;
    
    // Receive buffer
    char recv_buffer[BUFFER_SIZE];
    int recv_buffer_size;
    
    // State
    connection_state_t state;
    
    // Loss simulation
    double loss_rate;
};

// Function declarations
void log_event(const char* format, ...);
void init_connection(struct connection* conn, int sockfd, double loss_rate);
int create_packet(struct sham_packet* packet, uint32_t seq, uint32_t ack, 
                  uint16_t flags, uint16_t window, const char* data, size_t data_len);
int send_packet(struct connection* conn, struct sham_packet* packet);
int receive_packet(struct connection* conn, struct sham_packet* packet);
int should_drop_packet(double loss_rate);
void start_timer(struct connection* conn, uint32_t seq_num);
void stop_timer(struct connection* conn, uint32_t seq_num);
int check_timeouts(struct connection* conn);
void calculate_md5(const char* filename);
int select_with_timeout(int sockfd, int timeout_ms);

// Network byte order conversion
void packet_to_network(struct sham_packet* packet);
void packet_from_network(struct sham_packet* packet);

#endif // SHAM_H