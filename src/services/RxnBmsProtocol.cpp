#include "RxnBmsProtocol.h"

#include <QElapsedTimer>
#include <QSerialPort>
#include <utility>

namespace {

class QtSerialRxnTransport final : public RxnBmsTransport {
public:
    bool open(const QString &name, QString *error) override {
        serial_.setPortName(name);
        serial_.setBaudRate(QSerialPort::Baud115200);
        serial_.setDataBits(QSerialPort::Data8);
        serial_.setParity(QSerialPort::NoParity);
        serial_.setStopBits(QSerialPort::OneStop);
        serial_.setFlowControl(QSerialPort::NoFlowControl);

        if (!serial_.open(QIODevice::ReadWrite)) {
            if (error) {
                *error = serial_.errorString();
            }
            return false;
        }

        serial_.clear(QSerialPort::AllDirections);
        return true;
    }

    void close() override {
        if (serial_.isOpen()) {
            serial_.close();
        }
    }

    bool isOpen() const override {
        return serial_.isOpen();
    }

    QString portName() const override {
        return serial_.portName();
    }

    void clearInput() override {
        serial_.clear(QSerialPort::Input);
    }

    qint64 write(const QByteArray &data) override {
        return serial_.write(data);
    }

    qint64 bytesToWrite() const override {
        return serial_.bytesToWrite();
    }

    bool waitForBytesWritten(int timeoutMs) override {
        return serial_.waitForBytesWritten(timeoutMs);
    }

    qint64 bytesAvailable() const override {
        return serial_.bytesAvailable();
    }

    bool waitForReadyRead(int timeoutMs) override {
        return serial_.waitForReadyRead(timeoutMs);
    }

    bool hasReadError() const override {
        const auto error = serial_.error();

        return error != QSerialPort::NoError
            && error != QSerialPort::TimeoutError;
    }

    QByteArray read(qint64 maxSize) override {
        return serial_.read(maxSize);
    }

    QString errorString() const override {
        return serial_.errorString();
    }

private:
    QSerialPort serial_;
};

std::unique_ptr<RxnBmsTransport> makeDefaultTransport() {
    return std::unique_ptr<RxnBmsTransport>(new QtSerialRxnTransport());
}

} // namespace

RxnBmsProtocol::RxnBmsProtocol(QObject *parent)
    : RxnBmsProtocol(makeDefaultTransport()) {
    // Retained for source compatibility with existing callers.
    // QSerialPort is owned by the transport, not parented to this argument.
    Q_UNUSED(parent);
}

RxnBmsProtocol::RxnBmsProtocol(
    std::unique_ptr<RxnBmsTransport> transport)
    : transport_(std::move(transport)) {
}

RxnBmsProtocol::~RxnBmsProtocol() {
    close();
}

bool RxnBmsProtocol::open(const QString &name, QString *error) {
    if (!transport_) {
        if (error) {
            *error = QStringLiteral("RXN transport is not available");
        }
        return false;
    }

    close();
    return transport_->open(name, error);
}

void RxnBmsProtocol::close() {
    if (transport_) {
        transport_->close();
    }
}

bool RxnBmsProtocol::isOpen() const {
    return transport_ && transport_->isOpen();
}

QString RxnBmsProtocol::portName() const {
    return transport_ ? transport_->portName() : QString();
}

QByteArray RxnBmsProtocol::makeReadCommand(Bank bank, quint16 address) {
    QByteArray packet(8, char(0));

    if (bank == Bank::RealTime) {
        // Empirically verified physical RXN utility profile:
        // 115200 baud, 8N1.
        // TX: 30 REG 00 00 00 00 00 55
        // The register address is a single byte.
        if (address > 0xff) {
            return {};
        }

        packet[0] = static_cast<char>(48); // Command byte 0x30
        packet[1] = static_cast<char>(address & 0xff);
        packet[7] = static_cast<char>(85); // Fixed request trailer
        return packet;
    }

    // Preserve the documented encoding for non-real-time banks.
    const quint8 command =
        static_cast<quint8>((static_cast<quint8>(bank) & 0x07u) << 4u);

    packet[0] = static_cast<char>(command);
    packet[1] = static_cast<char>((address >> 8) & 0xff);
    packet[2] = static_cast<char>(address & 0xff);
    packet[7] = static_cast<char>(85);

    return packet;
}

bool RxnBmsProtocol::readExact(
    int count,
    QByteArray *out,
    QString *error,
    QElapsedTimer *timer) {

    out->clear();

    if (!transport_) {
        if (error) {
            *error = QStringLiteral("RXN transport is not available");
        }
        return false;
    }

    while (out->size() < count && timer->elapsed() < timeoutMs_) {
        if (transport_->bytesAvailable() == 0) {
            const int remaining =
                qMax(1, timeoutMs_ - static_cast<int>(timer->elapsed()));

            if (!transport_->waitForReadyRead(remaining)) {
                if (transport_->hasReadError()) {
                    if (error) {
                        *error = QStringLiteral(
                            "Transport read error: %1")
                            .arg(transport_->errorString());
                    }
                    return false;
                }

                continue;
            }
        }

        const QByteArray chunk =
            transport_->read(count - out->size());

        if (chunk.isEmpty()) {
            if (error) {
                *error = QStringLiteral(
                    "Transport read made no progress: %1")
                    .arg(transport_->errorString());
            }
            return false;
        }

        *out += chunk;
    }

    if (out->size() != count) {
        if (error) {
            *error = QStringLiteral(
                "Response timeout/incomplete frame: received %1 of %2 "
                "bytes within %3 ms")
                .arg(out->size())
                .arg(count)
                .arg(timeoutMs_);
        }
        return false;
    }

    return true;
}


RxnBmsProtocol::Result RxnBmsProtocol::transactRead(
    Bank bank,
    quint16 address,
    int dataBytes) {

    Result result;

    switch (bank) {
    case Bank::Configuration:
    case Bank::RealTime:
    case Bank::Control:
    case Bank::Historical:
        break;

    default:
        result.error = QStringLiteral("Invalid RXN register bank");
        return result;
    }

    if (!isOpen()) {
        result.error = QStringLiteral("Serial port is not open");
        return result;
    }

    if (dataBytes < 0 || dataBytes > 2048) {
        result.error =
            QStringLiteral("Invalid expected response data length");
        return result;
    }

    // The physical real-time profile has only been verified for
    // one-byte and two-byte register values.
    if (bank == Bank::RealTime
        && (address > 0xff || dataBytes > 2)) {
        result.error = QStringLiteral(
            "Unverified real-time register address or response length");
        return result;
    }

    transport_->clearInput();

    const QByteArray request = makeReadCommand(bank, address);

    if (request.size() != 8) {
        result.error = QStringLiteral(
            "Could not construct an 8-byte RXN read command");
        return result;
    }

    const qint64 accepted = transport_->write(request);

    if (accepted != request.size()) {
        result.error =
            QStringLiteral("Failed to transmit: could not queue complete 8-byte command: %1")
                .arg(transport_->errorString());
        return result;
    }

    QElapsedTimer writeTimer;
    writeTimer.start();

    while (transport_->bytesToWrite() > 0) {
        const int remaining =
            timeoutMs_ - static_cast<int>(writeTimer.elapsed());

        if (remaining <= 0
            || !transport_->waitForBytesWritten(remaining)) {

            result.error =
                QStringLiteral("Command transmission timeout/error: %1")
                    .arg(transport_->errorString());
            return result;
        }
    }

    // One deadline for the complete response: ACK plus response body.
    QElapsedTimer timer;
    timer.start();

    QByteArray ackFrame;

    if (!readExact(1, &ackFrame, &result.error, &timer)) {
        result.rawResponse = ackFrame;
        return result;
    }

    result.rawResponse = ackFrame;

    const quint8 ackValue =
        static_cast<quint8>(ackFrame.at(0));

    result.ack = static_cast<Ack>(ackValue);

    // Empirical physical RXN response:
    // - 1-byte or 2-byte real-time value: ACK + 3 following bytes.
    // - Zero-length read: ACK + one following byte.
    // - Other banks retain the documented data-plus-trailer framing.
    // NACK response: ACK + seven remaining bytes.
    int bodyBytes = 7;

    if (ackValue == static_cast<quint8>(Ack::Success)) {
        if (bank == Bank::RealTime && dataBytes > 0) {
            bodyBytes = 3;
        } else {
            bodyBytes = dataBytes + 1;
        }
    }

    QByteArray body;

    if (!readExact(bodyBytes, &body, &result.error, &timer)) {
        result.rawResponse += body;
        return result;
    }

    result.rawResponse += body;

    if (ackValue != static_cast<quint8>(Ack::Success)) {
        result.error =
            QStringLiteral("RXN BMS NACK %1: %2")
                .arg(ackValue)
                .arg(ackDescription(ackValue));

        return result;
    }

    // The physical RXN utility profile does not validate the
    // trailing response bytes. Keep them in rawResponse for diagnostics.
    result.data = body.left(dataBytes);
    result.ok = true;

    return result;
}


RxnBmsProtocol::Result RxnBmsProtocol::readRegister(
    Bank bank,
    quint16 address,
    int bytes) {

    return transactRead(bank, address, bytes);
}

RxnBmsProtocol::Result RxnBmsProtocol::readRealTimeRegister(
    quint16 address,
    int bytes) {

    return transactRead(Bank::RealTime, address, bytes);
}

QVector<RxnBmsProtocol::Result>
RxnBmsProtocol::readRealTimeRegisters(
    const QVector<quint16> &addresses) {

    QVector<Result> results;
    results.reserve(addresses.size());

    for (quint16 address : addresses) {
        results.push_back(readRealTimeRegister(address, 2));
    }

    return results;
}

QString RxnBmsProtocol::ackDescription(quint8 value) {
    switch (static_cast<Ack>(value)) {
    case Ack::Success:
        return QStringLiteral("SUCCESS");

    case Ack::BankError:
        return QStringLiteral("BANK_ERR - invalid bank");

    case Ack::AddressError:
        return QStringLiteral("ADD_ERR - invalid register address");

    case Ack::DataError:
        return QStringLiteral("DATA_ERR - invalid data");

    case Ack::AccessError:
        return QStringLiteral("ACCESS_ERR - register not accessible/read-only");

    case Ack::ChecksumError:
        return QStringLiteral("CHECKSUM_ERR - invalid checksum");
    }

    return QStringLiteral("Unknown acknowledgement");
}
