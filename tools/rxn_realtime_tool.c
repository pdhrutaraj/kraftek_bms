
/*
 * KRAFTEK BMS - RXN X3 Generic RS-485 Real-Time Tool
 *
 * Protocol:
 *   Baud       : 115200
 *   Data       : 8 bits
 *   Parity     : None
 *   Stop bits  : 1
 *
 * Request:
 *   [48, REGISTER, 0, 0, 0, 0, 0, 85]
 *
 * Response:
 *   [ACK, DATA0, DATA1, DATA2]
 *
 * Usage:
 *   ./rxn_realtime_tool DEVICE REGISTER [INTERVAL_MS]
 *
 * Examples:
 *   ./rxn_realtime_tool /dev/ttyUSB0 18
 *   ./rxn_realtime_tool /dev/ttyUSB0 70 500
 *   ./rxn_realtime_tool /dev/ttyUSB0 15 1000
 *
 * INTERVAL_MS = 0 performs one transaction.
 * Ctrl+C stops continuous monitoring.
 *
 * This tool displays raw responses only. It does not assume
 * register-specific data types, scaling or engineering units.
 */

#define _DEFAULT_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <termios.h>

#define BAUD_RATE B115200
#define RESPONSE_LENGTH 4
#define RESPONSE_TIMEOUT_MS 500

static volatile sig_atomic_t running = 1;

static void handle_signal(int signal_number)
{
    (void)signal_number;
    running = 0;
}

static long long monotonic_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    return ((long long)ts.tv_sec * 1000LL) +
           (ts.tv_nsec / 1000000LL);
}

static void print_timestamp(void)
{
    struct timespec ts;
    struct tm local_time;
    char buffer[32];

    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &local_time);

    strftime(buffer, sizeof(buffer),
             "%Y-%m-%d %H:%M:%S", &local_time);

    printf("[%s.%03ld] ", buffer, ts.tv_nsec / 1000000L);
}

static void print_bytes(const char *label,
                        const uint8_t *data,
                        size_t length)
{
    printf("%s DEC: ", label);

    for (size_t i = 0; i < length; ++i)
        printf("%s%u", i ? " " : "", data[i]);

    printf(" | HEX: ");

    for (size_t i = 0; i < length; ++i)
        printf("%s%02X", i ? " " : "", data[i]);

    printf("\n");
}

static int configure_serial(int fd)
{
    struct termios tty;

    if (tcgetattr(fd, &tty) != 0) {
        perror("tcgetattr");
        return -1;
    }

    cfmakeraw(&tty);

    if (cfsetispeed(&tty, BAUD_RATE) != 0 ||
        cfsetospeed(&tty, BAUD_RATE) != 0) {
        perror("Setting baud rate");
        return -1;
    }

    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8 | CLOCAL | CREAD;

    tty.c_cflag &= ~(PARENB | CSTOPB);

#ifdef CRTSCTS
    tty.c_cflag &= ~CRTSCTS;
#endif

    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        perror("tcsetattr");
        return -1;
    }

    tcflush(fd, TCIOFLUSH);

    return 0;
}

static int write_request(int fd, const uint8_t *request,
                         size_t length)
{
    size_t written = 0;

    while (written < length) {
        ssize_t result = write(fd, request + written,
                               length - written);

        if (result < 0) {
            if (errno == EINTR)
                continue;

            perror("Serial write");
            return -1;
        }

        if (result == 0) {
            fprintf(stderr, "Serial write returned zero.\n");
            return -1;
        }

        written += (size_t)result;
    }

    if (tcdrain(fd) != 0) {
        perror("tcdrain");
        return -1;
    }

    return 0;
}

static int read_response(int fd, uint8_t *response,
                         size_t expected_length, int timeout_ms)
{
    size_t received = 0;
    long long deadline = monotonic_ms() + timeout_ms;

    while (received < expected_length && running) {
        long long remaining = deadline - monotonic_ms();

        if (remaining <= 0)
            break;

        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int result = poll(&pfd, 1, (int)remaining);

        if (result < 0) {
            if (errno == EINTR)
                continue;

            perror("Serial poll");
            return -1;
        }

        if (result == 0)
            break;

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "Serial port error or disconnect.\n");
            return -1;
        }

        if (pfd.revents & POLLIN) {
            ssize_t count = read(fd,
                                 response + received,
                                 expected_length - received);

            if (count < 0) {
                if (errno == EINTR || errno == EAGAIN)
                    continue;

                perror("Serial read");
                return -1;
            }

            received += (size_t)count;
        }
    }

    return (int)received;
}

static void sleep_ms(unsigned int milliseconds)
{
    struct timespec delay;

    delay.tv_sec = milliseconds / 1000;
    delay.tv_nsec = (long)(milliseconds % 1000) * 1000000L;

    while (running && nanosleep(&delay, &delay) != 0) {
        if (errno != EINTR)
            break;
    }
}

static void usage(const char *program)
{
    printf("\nRXN X3 Generic RS-485 Real-Time Tool\n\n");
    printf("Usage:\n");
    printf("  %s DEVICE REGISTER [INTERVAL_MS]\n\n", program);
    printf("Examples:\n");
    printf("  %s /dev/ttyUSB0 18\n", program);
    printf("  %s /dev/ttyUSB0 70 500\n", program);
    printf("  %s /dev/ttyUSB0 15 1000\n", program);
    printf("  %s /dev/ttyUSB0 18 0  (single read)\n\n", program);
}

int main(int argc, char *argv[])
{
    if (argc < 3 || argc > 4) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    char *end = NULL;

    errno = 0;
    unsigned long register_value = strtoul(argv[2], &end, 10);

    if (errno || end == argv[2] || *end != '\0' ||
        register_value > 255) {
        fprintf(stderr, "Invalid register address: %s\n", argv[2]);
        return EXIT_FAILURE;
    }

    unsigned long interval = 500;

    if (argc == 4) {
        errno = 0;
        interval = strtoul(argv[3], &end, 10);

        if (errno || end == argv[3] || *end != '\0' ||
            interval > 60000) {
            fprintf(stderr, "Invalid interval. Use 0–60000 ms.\n");
            return EXIT_FAILURE;
        }
    }

    const uint8_t register_address = (uint8_t)register_value;

    const uint8_t request[8] = {
        48,
        register_address,
        0, 0, 0, 0, 0,
        85
    };

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    int fd = open(argv[1], O_RDWR | O_NOCTTY | O_NONBLOCK);

    if (fd < 0) {
        perror("Opening serial port");
        return EXIT_FAILURE;
    }

    if (configure_serial(fd) != 0) {
        close(fd);
        return EXIT_FAILURE;
    }

    printf("\n====================================================\n");
    printf("       RXN X3 GENERIC REAL-TIME RS-485 TOOL\n");
    printf("====================================================\n");
    printf("Port       : %s\n", argv[1]);
    printf("Baud       : 115200\n");
    printf("Format     : 8N1\n");
    printf("Register   : %u\n", register_address);
    printf("Interval   : %lu ms\n", interval);
    printf("Timeout    : %d ms\n", RESPONSE_TIMEOUT_MS);
    printf("====================================================\n");

    print_bytes("REQUEST ", request, sizeof(request));

    unsigned long transaction = 0;

    while (running) {
        uint8_t response[RESPONSE_LENGTH] = {0};

        /*
         * Discard stale input before each new transaction.
         * Do not run another application against this serial port.
         */
        tcflush(fd, TCIFLUSH);

        print_timestamp();
        printf("TX #%lu | REG %u\n",
               ++transaction, register_address);

        if (write_request(fd, request, sizeof(request)) != 0)
            break;

        int count = read_response(fd, response,
                                  RESPONSE_LENGTH,
                                  RESPONSE_TIMEOUT_MS);

        if (count == RESPONSE_LENGTH) {
            print_bytes("RX       ", response, sizeof(response));

            if (response[0] == 1) {
                printf("           ACK: VALID\n");
                printf("           RAW DATA: %u %u %u\n",
                       response[1], response[2], response[3]);
            } else {
                printf("           ACK: INVALID (expected 1, received %u)\n",
                       response[0]);
            }
        } else if (count >= 0) {
            printf("           TIMEOUT / INCOMPLETE RESPONSE: "
                   "%d of %d bytes\n",
                   count, RESPONSE_LENGTH);

            if (count > 0)
                print_bytes("PARTIAL RX", response, (size_t)count);
        } else {
            printf("           ERROR receiving response\n");
            break;
        }

        printf("----------------------------------------------------\n");
        fflush(stdout);

        if (interval == 0)
            break;

        sleep_ms((unsigned int)interval);
    }

    printf("\nStopping RXN X3 communication tool.\n");

    close(fd);

    return EXIT_SUCCESS;
}

