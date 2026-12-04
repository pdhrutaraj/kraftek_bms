
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <sys/select.h>
#include <sys/time.h>
#include <errno.h>
#include <time.h>

#define UART_PORT "/dev/ttyUSB0"
#define UART_BAUD B115200
#define RESPONSE_SIZE 4
#define RESPONSE_TIMEOUT_MS 500
#define POLL_INTERVAL_MS 1000

static const uint8_t cell_commands[4][8] = {
    {48, 101, 0, 0, 0, 0, 0, 85},
    {48, 102, 0, 0, 0, 0, 0, 85},
    {48, 103, 0, 0, 0, 0, 0, 85},
    {48, 104, 0, 0, 0, 0, 0, 85}
};

static int configure_uart(int fd)
{
    struct termios tty;

    if (tcgetattr(fd, &tty) != 0) {
        perror("tcgetattr");
        return -1;
    }

    cfmakeraw(&tty);

    tty.c_cflag &= ~(PARENB | CSTOPB | CSIZE);
    tty.c_cflag |= CS8 | CREAD | CLOCAL;

    tty.c_iflag &= ~(IXON | IXOFF | IXANY);
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 0;

    cfsetispeed(&tty, UART_BAUD);
    cfsetospeed(&tty, UART_BAUD);

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        perror("tcsetattr");
        return -1;
    }

    return 0;
}

static long elapsed_ms(struct timespec start,
                       struct timespec now)
{
    return (now.tv_sec - start.tv_sec) * 1000L +
           (now.tv_nsec - start.tv_nsec) / 1000000L;
}

static int read_response(int fd, uint8_t *response,
                         size_t expected_length,
                         int timeout_ms)
{
    size_t received_total = 0;
    struct timespec start, now;

    clock_gettime(CLOCK_MONOTONIC, &start);

    while (received_total < expected_length) {

        clock_gettime(CLOCK_MONOTONIC, &now);

        long remaining =
            timeout_ms - elapsed_ms(start, now);

        if (remaining <= 0)
            return -1;

        fd_set readfds;
        FD_ZERO(&readfds);
        FD_SET(fd, &readfds);

        struct timeval timeout;
        timeout.tv_sec = remaining / 1000;
        timeout.tv_usec = (remaining % 1000) * 1000;

        int result = select(fd + 1, &readfds,
                            NULL, NULL, &timeout);

        if (result < 0) {
            if (errno == EINTR)
                continue;

            perror("select");
            return -1;
        }

        if (result == 0)
            return -1;

        ssize_t n = read(fd,
                         response + received_total,
                         expected_length - received_total);

        if (n > 0) {
            received_total += (size_t)n;
        } else if (n < 0 &&
                   errno != EAGAIN &&
                   errno != EINTR) {
            perror("read");
            return -1;
        }
    }

    return (int)received_total;
}

static int read_cell_voltage(int fd, int cell,
                             float *voltage)
{
    uint8_t response[RESPONSE_SIZE] = {0};

    const uint8_t *command = cell_commands[cell];

    /* Remove stale received data before this request. */
    if (tcflush(fd, TCIFLUSH) != 0) {
        perror("tcflush");
        return -1;
    }

    ssize_t sent = write(fd, command, 8);

    if (sent != 8) {
        printf("Cell %d: TX failed\n", cell + 1);
        return -1;
    }

    if (tcdrain(fd) != 0) {
        perror("tcdrain");
        return -1;
    }

    int n = read_response(fd, response,
                          RESPONSE_SIZE,
                          RESPONSE_TIMEOUT_MS);

    if (n != RESPONSE_SIZE) {
        printf("Cell %d: Response timeout/incomplete\n",
               cell + 1);
        return -1;
    }

    printf("Cell %d RX: [%u, %u, %u, %u]\n",
           cell + 1,
           response[0],
           response[1],
           response[2],
           response[3]);

    /* ACK = 1 means successful read. */
    if (response[0] != 1) {
        printf("Cell %d: BMS error, ACK=%u\n",
               cell + 1, response[0]);
        return -1;
    }

    /* Little-endian data decoding. */
    uint16_t raw =
        (uint16_t)response[1] |
        ((uint16_t)response[2] << 8);

    *voltage = raw / 1000.0f;

    return 0;
}

int main(int argc, char *argv[])
{
    const char *port = UART_PORT;

    if (argc > 1)
        port = argv[1];

    printf("RXN X3 REALTIME CELL VOLTAGE MONITOR\n");
    printf("Port: %s\n", port);
    printf("Baud: 115200, 8N1\n\n");

    int fd = open(port, O_RDWR | O_NOCTTY | O_NONBLOCK);

    if (fd < 0) {
        perror("open UART");
        return 1;
    }

    if (configure_uart(fd) != 0) {
        close(fd);
        return 1;
    }

    printf("UART configured successfully.\n");
    printf("Press Ctrl+C to stop.\n\n");

    while (1) {

        float voltage[4] = {0};
        int valid[4] = {0};

        for (int i = 0; i < 4; i++) {
            valid[i] =
                (read_cell_voltage(fd, i, &voltage[i]) == 0);
        }

        printf("\n========== BATTERY VOLTAGES ==========\n");

        float total = 0.0f;
        int all_valid = 1;

        for (int i = 0; i < 4; i++) {

            if (valid[i]) {
                printf("Cell %d Voltage : %.3f V\n",
                       i + 1, voltage[i]);

                total += voltage[i];
            } else {
                printf("Cell %d Voltage : ERROR\n", i + 1);
                all_valid = 0;
            }
        }

        if (all_valid) {
            printf("--------------------------------------\n");
            printf("Total Bank Voltage: %.3f V\n", total);
        } else {
            printf("Total Bank Voltage: INVALID\n");
        }

        printf("======================================\n\n");
        fflush(stdout);

        usleep(POLL_INTERVAL_MS * 1000);
    }

    close(fd);
    return 0;
}

