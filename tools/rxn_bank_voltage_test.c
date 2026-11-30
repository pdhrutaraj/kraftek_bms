#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <errno.h>

int main(void)
{
    int fd = open("/dev/ttyUSB0", O_RDWR | O_NOCTTY);
    if (fd < 0) {
        perror("open");
        return 1;
    }

    struct termios tty;
    memset(&tty, 0, sizeof(tty));

    if (tcgetattr(fd, &tty) != 0) {
        perror("tcgetattr");
        close(fd);
        return 1;
    }

    cfsetispeed(&tty, B115200);
    cfsetospeed(&tty, B115200);

    tty.c_cflag &= ~(PARENB | CSTOPB | CSIZE);
    tty.c_cflag |= CS8 | CLOCAL | CREAD;
    tty.c_lflag = 0;
    tty.c_iflag = 0;
    tty.c_oflag = 0;
    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 10;

    tcsetattr(fd, TCSANOW, &tty);
    tcflush(fd, TCIOFLUSH);

    uint8_t tx[8] = {48, 15, 0, 0, 0, 0, 0, 85};
    uint8_t rx[4] = {0};

    printf("RXN X3 BANK VOLTAGE TEST\n");
    printf("Register: 15 (VBAT)\n");
    printf("TX: ");

    for (int i = 0; i < 8; i++)
        printf("%u ", tx[i]);

    printf("\n");

    if (write(fd, tx, sizeof(tx)) != sizeof(tx)) {
        perror("write");
        close(fd);
        return 1;
    }

    tcdrain(fd);

    int n = read(fd, rx, sizeof(rx));

    printf("RX (%d bytes): ", n);

    for (int i = 0; i < n; i++)
        printf("%u ", rx[i]);

    printf("\n");

    close(fd);
    return 0;
}
