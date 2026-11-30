
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <termios.h>

#define BAUDRATE B115200
#define FRAME_SIZE 8
#define MAX_RESPONSE 64

#define FIRST_BYTE_TIMEOUT_MS 1000
#define INTER_BYTE_TIMEOUT_MS 150

#define RXN_COMMAND_READ 48
#define RXN_CHECKSUM 85

#define REG_IBAT 19
#define REG_IBAT_DIR 20

static int configure_serial(int fd)
{
    struct termios tty;

    if (tcgetattr(fd, &tty) != 0) {
        perror("tcgetattr");
        return -1;
    }

    cfmakeraw(&tty);

    if (cfsetispeed(&tty, BAUDRATE) != 0 ||
        cfsetospeed(&tty, BAUDRATE) != 0) {
        perror("Serial speed configuration");
        return -1;
    }

    tty.c_cflag &= ~(CSIZE | PARENB | CSTOPB);

#ifdef CRTSCTS
    tty.c_cflag &= ~CRTSCTS;
#endif

    tty.c_cflag |= CS8 | CLOCAL | CREAD;

    tty.c_iflag &= ~(IXON | IXOFF | IXANY);

    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        perror("tcsetattr");
        return -1;
    }

    tcflush(fd, TCIOFLUSH);

    return 0;
}

static void print_decimal(const char *label,
                          const uint8_t *data,
                          size_t length)
{
    printf("%s", label);

    for (size_t i = 0; i < length; i++) {
        printf("%s%u", i == 0 ? "" : " ", data[i]);
    }

    printf("\n");
}

static int read_response(int fd,
                         uint8_t *response,
                         size_t capacity)
{
    size_t total = 0;
    int timeout = FIRST_BYTE_TIMEOUT_MS;

    while (total < capacity) {

        struct pollfd pfd = {
            .fd = fd,
            .events = POLLIN,
            .revents = 0
        };

        int result = poll(&pfd, 1, timeout);

        if (result < 0) {
            if (errno == EINTR)
                continue;

            perror("poll");
            return -1;
        }

        if (result == 0)
            break;

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
            break;

        if (pfd.revents & POLLIN) {

            ssize_t count = read(fd,
                                 response + total,
                                 capacity - total);

            if (count > 0) {
                total += (size_t)count;
                timeout = INTER_BYTE_TIMEOUT_MS;
            }
            else if (count < 0 &&
                     errno != EINTR &&
                     errno != EAGAIN) {
                perror("read");
                return -1;
            }
        }
    }

    return (int)total;
}

/*
 * Experimental request format validated by successful
 * temperature and current-register ACK responses.
 *
 * TX:
 * 48, register, 0, 0, 0, 0, 0, 85
 *
 * Baud: 115200
 * Format: 8N1
 */
static int read_register(int fd,
                         uint8_t address,
                         uint8_t *response)
{
    uint8_t request[FRAME_SIZE] = {
        RXN_COMMAND_READ,
        address,
        0,
        0,
        0,
        0,
        0,
        RXN_CHECKSUM
    };

    memset(response, 0, MAX_RESPONSE);

    printf("\n========================================\n");
    printf("REGISTER: %u\n", address);
    printf("BAUD RATE: 115200\n");
    printf("FORMAT: 8N1\n");

    print_decimal("TX DECIMAL: ", request, FRAME_SIZE);

    tcflush(fd, TCIFLUSH);

    ssize_t written = write(fd, request, FRAME_SIZE);

    if (written != FRAME_SIZE) {
        perror("Serial write");
        return -1;
    }

    if (tcdrain(fd) != 0) {
        perror("tcdrain");
        return -1;
    }

    int length = read_response(fd, response, MAX_RESPONSE);

    if (length < 0)
        return -1;

    if (length == 0) {
        printf("RX: NO RESPONSE / TIMEOUT\n");
        return 0;
    }

    print_decimal("RX DECIMAL: ", response, (size_t)length);

    return length;
}

static int check_ack(const uint8_t *response, int length)
{
    if (length <= 0)
        return 0;

    if (response[0] == 1) {
        printf("ACK: SUCCESS\n");
        return 1;
    }

    printf("NACK: %u - ", response[0]);

    switch (response[0]) {
        case 30:
            printf("BANK ERROR\n");
            break;

        case 31:
            printf("ADDRESS ERROR\n");
            break;

        case 32:
            printf("DATA ERROR\n");
            break;

        case 33:
            printf("ACCESS ERROR\n");
            break;

        case 34:
            printf("CHECKSUM ERROR\n");
            break;

        default:
            printf("UNKNOWN RESPONSE\n");
            break;
    }

    return 0;
}

/*
 * Register 19: IBAT
 * Data type: Uint16
 *
 * Current scaling is not yet verified.
 */
static void analyze_current(const uint8_t *response, int length)
{
    printf("\n----------------------------------------\n");
    printf("BATTERY CURRENT - REGISTER 19 (IBAT)\n");

    if (!check_ack(response, length))
        return;

    if (length != 4) {
        printf("Unexpected response length: %d bytes\n", length);
        printf("Expected: ACK + 2 data bytes + checksum\n");
        return;
    }

    uint16_t raw_current =
        ((uint16_t)response[1] << 8) |
        (uint16_t)response[2];

    printf("RAW CURRENT: %u\n", raw_current);
    printf("CURRENT UNIT: NOT YET VERIFIED\n");
    printf("CHECKSUM BYTE: %u\n", response[3]);

    printf("CURRENT CONVERSION: NOT APPLIED\n");
}

/*
 * Register 20: IBAT_DIR
 *
 * 0 = STB
 * 1 = CHR
 * 2 = DCHR
 *
 * Observed response format:
 * ACK + data + 2 additional bytes
 *
 * The meaning of the final two bytes remains unverified.
 */
static void analyze_direction(const uint8_t *response, int length)
{
    printf("\n----------------------------------------\n");
    printf("CURRENT DIRECTION - REGISTER 20 (IBAT_DIR)\n");

    if (!check_ack(response, length))
        return;

    if (length != 4) {
        printf("Unexpected response length: %d bytes\n", length);
        printf("Observed expected response length: 4 bytes\n");
        return;
    }

    uint8_t direction = response[1];

    printf("DIRECTION RAW VALUE: %u\n", direction);

    switch (direction) {

        case 0:
            printf("DIRECTION: STANDBY (STB)\n");
            break;

        case 1:
            printf("DIRECTION: CHARGING (CHR)\n");
            break;

        case 2:
            printf("DIRECTION: DISCHARGING (DCHR)\n");
            break;

        default:
            printf("DIRECTION: UNKNOWN CODE\n");
            break;
    }

    printf("RESPONSE BYTE 2: %u\n", response[2]);
    printf("RESPONSE BYTE 3: %u\n", response[3]);

    printf("NOTE: Additional response bytes retained for analysis.\n");
}

int main(int argc, char *argv[])
{
    const char *port =
        (argc > 1) ? argv[1] : "/dev/ttyUSB0";

    printf("\n========================================\n");
    printf(" RXN X3 CURRENT REGISTER DIAGNOSTICS\n");
    printf("========================================\n");

    printf("PORT: %s\n", port);
    printf("BAUD RATE: 115200\n");
    printf("FORMAT: 8N1\n");
    printf("COMMAND BYTE: 48\n");
    printf("CHECKSUM BYTE: 85\n");

    printf("\nREGISTER DEFINITIONS:\n");
    printf("19 = IBAT     (Uint16)\n");
    printf("20 = IBAT_DIR (0 STB, 1 CHR, 2 DCHR)\n");

    int fd = open(port, O_RDWR | O_NOCTTY | O_SYNC);

    if (fd < 0) {
        perror("Unable to open serial port");
        return 1;
    }

    if (configure_serial(fd) != 0) {
        close(fd);
        return 1;
    }

    uint8_t response[MAX_RESPONSE];

    /* Read battery current */
    int length = read_register(fd, REG_IBAT, response);

    if (length >= 0)
        analyze_current(response, length);

    usleep(200000);

    /* Read battery current direction */
    length = read_register(fd, REG_IBAT_DIR, response);

    if (length >= 0)
        analyze_direction(response, length);

    close(fd);

    printf("\n========================================\n");
    printf(" DIAGNOSTICS COMPLETED\n");
    printf("========================================\n");

    return 0;
}

