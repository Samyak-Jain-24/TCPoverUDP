# TCPoverUDP - S.H.A.M. Protocol Implementation

A reliable data transfer protocol built on top of UDP sockets, implementing TCP-like features including connection establishment, flow control, sliding window, and graceful termination.

## Overview

The **S.H.A.M. (Simple Handshake And Messaging)** protocol provides reliable, ordered delivery of data over an unreliable UDP transport layer. By building directly on UDP, this project implements the core reliability mechanisms that make TCP work, offering both educational insight and a lightweight alternative for reliable messaging.

### Key Features Implemented

- **Three-Way Handshake**: Secure connection establishment (`SYN` -> `SYN-ACK` -> `ACK`).
- **Sliding Window Protocol**: Efficient data transfer supporting multiple in-flight packets.
- **Cumulative Acknowledgments**: Robust packet acknowledgment to handle out-of-order delivery.
- **Flow Control**: Receiver-side advertised window sizes to prevent buffer overflow.
- **Timer-Based Retransmission**: Configurable timeout (RTO) for recovering lost packets.
- **Graceful Termination**: TCP-like connection teardown via `FIN`/`ACK` exchange.
- **Simulated Packet Loss**: Built-in network unreliability simulation for rigorous testing.
- **Interactive Chat Mode**: Bidirectional text communication over the reliable UDP tunnel.

## Project Structure

```text
networking/
├── sham.h       # Protocol header definitions, state enums, and shared structures
├── client.c     # Client-side implementation (file sender / chat client)
├── server.c     # Server-side implementation (file receiver / chat server)
└── Makefile     # Build configuration and test targets
```

## Getting Started

### Prerequisites

- GCC compiler with C99 support
- OpenSSL development libraries (used for MD5 checksum verification of transferred files)
  - **Ubuntu/Debian**: `sudo apt-get install libssl-dev`
  - **macOS**: `brew install openssl`

### Building the Project

```bash
cd networking
make clean
make all
```

## Usage

The project supports two primary modes of operation: **File Transfer Mode** and **Chat Mode**.

### 1. File Transfer Mode (Default)

Allows you to reliably transfer a file from the client to the server over UDP.

**Start the Server:**
```bash
./server <port> [loss_rate]
# Example: ./server 8080 0.1  (Starts server on port 8080 with 10% simulated packet loss)
```

**Run the Client:**
```bash
./client <server_ip> <port> <input_file> <output_file_name> [loss_rate]
# Example: ./client 127.0.0.1 8080 my_file.txt received_file.txt 0.1
```

*Note: The server will compute and print the MD5 checksum of the received file upon completion to verify integrity.*

### 2. Interactive Chat Mode

Provides a real-time, bidirectional chat interface over the reliable S.H.A.M. protocol.

**Start the Server:**
```bash
./server <port> --chat
```

**Run the Client:**
```bash
./client <server_ip> <port> --chat
```

Type your messages and press `Enter` to send. Type `/quit` to gracefully terminate the connection.

## Testing & Debugging

The `Makefile` includes several helpful targets for quick testing:

- `make test-file`: Generates a sample `test_input.txt` file.
- `make test-loss`: Runs a local transfer with 10% packet loss.
- `make test-log`: Runs a local transfer with verbose protocol logging enabled.

**Enable Debug Logging Manually:**
Set the `RUDP_LOG` environment variable to see detailed protocol events (packet drops, sequence numbers, flow window updates, and retransmissions).
```bash
export RUDP_LOG=1
./server 8080
```
This generates `server_log.txt` and `client_log.txt` in the working directory.

## Protocol Internals

### Header Structure

The protocol uses a custom 12-byte header transmitted in network byte order:

```c
struct sham_header {
    uint32_t seq_num;     // Sequence Number (4 bytes)
    uint32_t ack_num;     // Acknowledgment Number (4 bytes)
    uint16_t flags;       // Control flags: SYN, ACK, FIN (2 bytes)
    uint16_t window_size; // Flow control advertised window (2 bytes)
};
```

### Protocol Flags

- `SHAM_SYN` (0x01): Synchronize sequence numbers to initiate a connection.
- `SHAM_ACK` (0x02): Acknowledgment field is valid.
- `SHAM_FIN` (0x04): No more data from sender.

## License

This project is open source and available under the [MIT License](LICENSE).
