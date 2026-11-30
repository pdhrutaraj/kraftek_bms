
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <termios.h>
#include <signal.h>
#include <time.h>

#define BAUDRATE B115200
#define FRAME_SIZE 8
#define MAX_RESPONSE 64

#define FIRST_BYTE_TIMEOUT_MS 500
#define INTER_BYTE_TIMEOUT_MS 100

#define RXN_COMMAND_READ 48
#define RXN_CHECKSUM 85

#define REG_IBAT 19
#define REG_IBAT_DIR 20

#define REFRESH_INTERVAL_US 500000

static volatile sig_atomic_t running = 1;

static void handle_signal(int signal_number)
{
    (void)signal_number;
    running = 0;
}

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

static int read_response(int fd,
                         uint8_t *response,
                         size_t capacity)
{
    size_t total = 0;
    int timeout = FIRST_BYTE_TIMEOUT_MS;

    while (running && total < capacity) {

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

    return read_response(fd, response, MAX_RESPONSE);
}

static int decode_current(const uint8_t *response,
                          int length,
                          uint16_t *raw_current)
{
    if (length != 4 || response[0] != 1)
        return 0;

    *raw_current =
        ((uint16_t)response[1] << 8) |
        response[2];

    return 1;
}

static int decode_direction(const uint8_t *response,
                            int length,
                            uint8_t *direction)
{
    if (length != 4 || response[0] != 1)
        return 0;

    *direction = response[1];

    return 1;
}

static const char *direction_text(uint8_t direction)
{
    switch (direction) {
        case 0:
            return "STANDBY";

        case 1:
            return "CHARGING";

        case 2:
            return "DISCHARGING";

        default:
            return "UNKNOWN";
    }
}

static void print_response(const char *name,
                           const uint8_t *response,
                           int length)
{
    printf("%s: ", name);

    if (length <= 0) {
        printf("NO RESPONSE\n");
        return;
    }

    for (int i = 0; i < length; i++)
        printf("%s%u", i ? " " : "", response[i]);

    printf("\n");
}

static void print_header(void)
{
    printf("\033[2J\033[H");

    printf("============================================================\n");
    printf("              RXN X3 REAL-TIME CURRENT MONITOR\n");
    printf("============================================================\n");

    printf("Port: /dev/ttyUSB0 | Baud: 115200 | Format: 8N1\n");
    printf("Command: 48 | Checksum: 85\n");
    printf("Refresh interval: 500 ms\n");

    printf("------------------------------------------------------------\n");
}

int main(int argc, char *argv[])
{
    const char *port =
        (argc > 1) ? argv[1] : "/dev/ttyUSB0";

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    printf("Opening RXN X3 serial port: %s\n", port);

    int fd = open(port, O_RDWR | O_NOCTTY | O_SYNC);

    if (fd < 0) {
        perror("Unable to open serial port");
        return 1;
    }

    if (configure_serial(fd) != 0) {
        close(fd);
        return 1;
    }

    uint8_t current_response[MAX_RESPONSE];
    uint8_t direction_response[MAX_RESPONSE];

    unsigned long cycle = 0;

    while (running) {

        memset(current_response, 0, sizeof(current_response));
        memset(direction_response, 0, sizeof(direction_response));

        int current_length =
            read_register(fd, REG_IBAT, current_response);

        if (!running)
            break;

        usleep(50000);

        int direction_length =
            read_register(fd, REG_IBAT_DIR, direction_response);

        if (!running)
            break;

        uint16_t raw_current = 0;
        uint8_t direction = 0;

        int current_valid =
            decode_current(current_response,
                           current_length,
                           &raw_current);

        int direction_valid =
            decode_direction(direction_response,
                              direction_length,
                              &direction);

        cycle++;

        print_header();

        printf("Cycle: %lu\n\n", cycle);

        printf("BATTERY CURRENT (REGISTER 19)\n");

        if (current_valid) {
            printf("  Raw current:       %u\n", raw_current);
            printf("  Measurement unit:  Not yet verified\n");
        } else {
            printf("  Reading: INVALID / NACK / TIMEOUT\n");
        }

        printf("\nCURRENT DIRECTION (REGISTER 20)\n");

        if (direction_valid) {
            printf("  Direction code:    %u\n", direction);
            printf("  Direction:         %s\n",
                   direction_text(direction));
        } else {
            printf("  Reading: INVALID / NACK / TIMEOUT\n");
        }

        printf("\nRAW RESPONSE DATA\n");

        print_response("  IBAT RX", current_response, current_length);
        print_response("  DIR  RX", direction_response, direction_length);

        printf("\n------------------------------------------------------------\n");

        printf("Adjust the variable resistor to observe readings.\n");
        printf("Press Ctrl+C to stop.\n");

        fflush(stdout);

        usleep(REFRESH_INTERVAL_US);
    }

    close(fd);

    printf("\nCurrent monitoring stopped.\n");

    return 0;
}

