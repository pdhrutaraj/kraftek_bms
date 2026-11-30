
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define DEFAULT_PORT       "/dev/ttyUSB0"
#define BAUD_RATE          B115200

#define IBAT_REGISTER      19
#define IBAT_DIR_REGISTER  20

#define RXN_COMMAND        48
#define RXN_CHECKSUM       85

#define RESPONSE_LENGTH    4
#define RESPONSE_TIMEOUT   300
#define REFRESH_INTERVAL   500

static volatile sig_atomic_t running = 1;

static void handle_signal(int signal_number)
{
    (void)signal_number;
    running = 0;
}

static void sleep_ms(unsigned int milliseconds)
{
    struct timespec delay;

    delay.tv_sec = milliseconds / 1000;
    delay.tv_nsec = (long)(milliseconds % 1000) * 1000000L;

    while (nanosleep(&delay, &delay) == -1 && errno == EINTR) {
        if (!running) {
            break;
        }
    }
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

    tty.c_cflag &= ~(PARENB | CSTOPB | CSIZE);
    tty.c_cflag |= CS8 | CLOCAL | CREAD;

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

/*
 * RXN X3 empirically verified request format:
 *
 * Byte 0: Command       = 48
 * Byte 1: Register
 * Byte 2: Dummy         = 0
 * Byte 3: Dummy         = 0
 * Byte 4: Dummy         = 0
 * Byte 5: Dummy         = 0
 * Byte 6: Dummy         = 0
 * Byte 7: Checksum      = 85
 *
 * All bytes are transmitted in decimal.
 */
static int send_register_request(int fd, uint8_t address)
{
    const uint8_t request[8] = {
        RXN_COMMAND,
        address,
        0,
        0,
        0,
        0,
        0,
        RXN_CHECKSUM
    };

    ssize_t written = write(fd, request, sizeof(request));

    if (written != (ssize_t)sizeof(request)) {
        if (written < 0) {
            perror("Writing RS-485 request");
        } else {
            fprintf(stderr, "Incomplete request transmission\n");
        }
        return -1;
    }

    tcdrain(fd);
    return 0;
}

/*
 * Read the four-byte response:
 *
 * Byte 0: ACK
 * Byte 1: Register data
 * Byte 2: Additional response byte
 * Byte 3: Additional response byte
 *
 * The meanings of bytes 2 and 3 have not been established.
 */
static int read_response(int fd, uint8_t response[RESPONSE_LENGTH])
{
    size_t received = 0;

    while (received < RESPONSE_LENGTH && running) {
        struct pollfd pfd;

        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;

        int result = poll(&pfd, 1, RESPONSE_TIMEOUT);

        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }

            perror("poll");
            return -1;
        }

        if (result == 0) {
            return -1;
        }

        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "Serial port error\n");
            return -1;
        }

        if (pfd.revents & POLLIN) {
            ssize_t count = read(
                fd,
                response + received,
                RESPONSE_LENGTH - received
            );

            if (count < 0) {
                if (errno == EINTR || errno == EAGAIN) {
                    continue;
                }

                perror("Reading RS-485 response");
                return -1;
            }

            received += (size_t)count;
        }
    }

    return received == RESPONSE_LENGTH ? 0 : -1;
}

static int read_register(
    int fd,
    uint8_t address,
    uint8_t response[RESPONSE_LENGTH])
{
    memset(response, 0, RESPONSE_LENGTH);

    /*
     * Discard stale input before each request.
     */
    tcflush(fd, TCIFLUSH);

    if (send_register_request(fd, address) != 0) {
        return -1;
    }

    if (read_response(fd, response) != 0) {
        return -1;
    }

    if (response[0] != 1) {
        fprintf(
            stderr,
            "Register %u returned ACK/NACK code %u\n",
            address,
            response[0]
        );
        return -1;
    }

    return 0;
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

static void print_response(
    const char *label,
    const uint8_t response[RESPONSE_LENGTH])
{
    printf(
        "  %-5s RX: %u %u %u %u\n",
        label,
        response[0],
        response[1],
        response[2],
        response[3]
    );
}

static void clear_screen(void)
{
    printf("\033[2J\033[H");
}

int main(int argc, char *argv[])
{
    const char *port = DEFAULT_PORT;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [serial_port]\n", argv[0]);
        return EXIT_FAILURE;
    }

    if (argc == 2) {
        port = argv[1];
    }

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);

    int fd = open(port, O_RDWR | O_NOCTTY | O_SYNC);

    if (fd < 0) {
        perror("Opening serial port");
        return EXIT_FAILURE;
    }

    if (configure_serial(fd) != 0) {
        close(fd);
        return EXIT_FAILURE;
    }

    unsigned int cycle = 0;

    while (running) {
        uint8_t ibat_response[RESPONSE_LENGTH];
        uint8_t direction_response[RESPONSE_LENGTH];

        int ibat_ok;
        int direction_ok;

        struct timespec cycle_start;
        clock_gettime(CLOCK_MONOTONIC, &cycle_start);

        cycle++;

        ibat_ok = read_register(
            fd,
            IBAT_REGISTER,
            ibat_response
        );

        /*
         * Short delay between consecutive register requests.
         */
        if (running) {
            sleep_ms(50);
        }

        direction_ok = read_register(
            fd,
            IBAT_DIR_REGISTER,
            direction_response
        );

        clear_screen();

        printf("============================================================\n");
        printf("              RXN X3 REAL-TIME CURRENT MONITOR\n");
        printf("============================================================\n");

        printf(
            "Port: %s | Baud: 115200 | Format: 8N1\n",
            port
        );

        printf(
            "Command: 48 | Checksum: 85\n"
        );

        printf(
            "Current scaling: 0.1 A per count (OEM confirmed)\n"
        );

        printf(
            "Refresh interval: 500 ms\n"
        );

        printf("------------------------------------------------------------\n");
        printf("Cycle: %u\n\n", cycle);

        printf("BATTERY CURRENT (REGISTER 19)\n");

        if (ibat_ok == 0) {
            /*
             * OEM-confirmed interpretation:
             * First data byte = current count.
             * Each count represents 0.1 A.
             */
            uint8_t raw_current = ibat_response[1];

            double current_a = raw_current * 0.1;

            printf(
                "  Raw current:       %u\n",
                raw_current
            );

            printf(
                "  Current:           %.1f A\n",
                current_a
            );

            printf(
                "  Measurement unit: 0.1 A/count\n"
            );
        } else {
            printf("  Current reading:   COMMUNICATION ERROR\n");
        }

        printf("\nCURRENT DIRECTION (REGISTER 20)\n");

        if (direction_ok == 0) {
            uint8_t direction = direction_response[1];

            printf(
                "  Direction code:    %u\n",
                direction
            );

            printf(
                "  Direction:         %s\n",
                direction_text(direction)
            );
        } else {
            printf("  Direction:         COMMUNICATION ERROR\n");
        }

        printf("\nRAW RESPONSE DATA\n");

        if (ibat_ok == 0) {
            print_response("IBAT", ibat_response);
        } else {
            printf("  IBAT RX: No valid response\n");
        }

        if (direction_ok == 0) {
            print_response("DIR", direction_response);
        } else {
            printf("  DIR   RX: No valid response\n");
        }

        printf("\n------------------------------------------------------------\n");
        printf("Adjust the variable resistor to observe readings.\n");
        printf("Press Ctrl+C to stop.\n");

        fflush(stdout);

        /*
         * Maintain approximately 500 ms between cycle starts.
         */
        struct timespec cycle_end;
        clock_gettime(CLOCK_MONOTONIC, &cycle_end);

        long elapsed_ms =
            (cycle_end.tv_sec - cycle_start.tv_sec) * 1000L +
            (cycle_end.tv_nsec - cycle_start.tv_nsec) / 1000000L;

        if (elapsed_ms < REFRESH_INTERVAL && running) {
            sleep_ms((unsigned int)(REFRESH_INTERVAL - elapsed_ms));
        }
    }

    printf("\nCurrent monitoring stopped.\n");

    close(fd);

    return EXIT_SUCCESS;
}

