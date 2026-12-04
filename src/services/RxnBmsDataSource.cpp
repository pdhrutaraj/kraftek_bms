#include "RxnBmsDataSource.h"

#include <QDebug>
#include <QStringList>

RxnBmsDataSource::RxnBmsDataSource(const QString &portName)
    : portName_(portName.trimmed())
{
    if (portName_.isEmpty())
        portName_ = QStringLiteral("/dev/ttyUSB0");
}

bool RxnBmsDataSource::ensureOpen(QString *error)
{
    if (protocol_.isOpen())
        return true;

    QString openError;
    if (!protocol_.open(portName_, &openError)) {
        if (error) {
            *error = QStringLiteral("Cannot open %1: %2")
                         .arg(portName_, openError);
        }
        return false;
    }

    lastReportedError_.clear();

    qInfo().noquote()
        << QStringLiteral("RXN serial link opened: %1, 115200 baud, 8N1")
               .arg(protocol_.portName());

    return true;
}

QList<BatteryReading> RxnBmsDataSource::readBatteries()
{
    lastCellReadings_.clear();

    QString openError;
    if (!ensureOpen(&openError)) {
        if (lastReportedError_ != openError) {
            qWarning().noquote() << openError;
            lastReportedError_ = openError;
        }
        return {};
    }

    // RXN registers 101..104: four cell voltages.
    // Confirmed decoding: little-endian uint16, millivolts.
    for (int index = 0; index < 4; ++index) {
        BatteryReading reading;
        reading.id = index + 1;
        reading.voltageV = 0.0;
        reading.temperatureC = 0.0;
        reading.socPct = 0.0;
        reading.sohPct = 0.0;

        reading.voltageValid = false;
        reading.temperatureValid = false;
        reading.socValid = false;
        reading.sohValid = false;
        reading.sensorValid = false;
        reading.timestamp = QDateTime::currentDateTime();

        const quint16 address =
            RxnBmsProtocol::RegCellVoltageArray + index;

        const auto result =
            protocol_.readRealTimeRegister(address, 2);

        if (result.ok && result.data.size() == 2) {
            const quint8 low =
                static_cast<quint8>(result.data.at(0));
            const quint8 high =
                static_cast<quint8>(result.data.at(1));

            const quint16 raw =
                static_cast<quint16>(low) |
                (static_cast<quint16>(high) << 8);

            if (raw != 0) {
                reading.voltageV =
                    static_cast<double>(raw) / 1000.0;
                reading.voltageValid = true;
                reading.sensorValid = true;

                qInfo().noquote()
                    << QStringLiteral(
                           "RXN cell %1: register=%2 raw=%3 voltage=%4 V")
                           .arg(reading.id)
                           .arg(address)
                           .arg(raw)
                           .arg(reading.voltageV, 0, 'f', 3);
            }
        }

        if (!reading.voltageValid) {
            const QString detail = !result.ok
                ? result.error
                : QStringLiteral("invalid response length or zero voltage");

            const QString message =
                QStringLiteral("RXN cell %1 register %2 unavailable: %3")
                    .arg(reading.id)
                    .arg(address)
                    .arg(detail);

            if (lastReportedError_ != message) {
                qWarning().noquote() << message;
                lastReportedError_ = message;
            }
        }

        // RXN registers 72..75: individual battery temperatures.
       // Verified response: ACK + raw temperature + two trailing bytes.
       // Conversion: Celsius = raw - 128; raw zero is invalid.
       const quint16 temperatureAddress =
           RxnBmsProtocol::RegBatteryTemperature + index;

       const auto temperatureResult =
           protocol_.readRealTimeRegister(temperatureAddress, 1);

       if (temperatureResult.ok &&
           temperatureResult.data.size() == 1 &&
           temperatureResult.rawResponse.size() == 4) {

           const quint8 rawTemperature =
               static_cast<quint8>(temperatureResult.data.at(0));

           if (rawTemperature != 0) {
               reading.temperatureC =
                   static_cast<double>(rawTemperature) - 128.0;
               reading.temperatureValid = true;

               qInfo().noquote()
                   << QStringLiteral(
                          "RXN battery %1 temperature: register=%2 raw=%3 value=%4 C")
                          .arg(reading.id)
                          .arg(temperatureAddress)
                          .arg(rawTemperature)
                          .arg(reading.temperatureC, 0, 'f', 1);
           } else {
               qWarning().noquote()
                   << QStringLiteral(
                          "RXN battery %1 temperature register %2 returned invalid raw value 0")
                          .arg(reading.id)
                          .arg(temperatureAddress);
           }
       } else {
           const QString detail = !temperatureResult.ok
               ? temperatureResult.error
               : QStringLiteral("unexpected response/data length: raw=%1, data=%2")
                     .arg(temperatureResult.rawResponse.size())
                     .arg(temperatureResult.data.size());

           qWarning().noquote()
               << QStringLiteral(
                      "RXN battery %1 temperature register %2 unavailable: %3")
                      .arg(reading.id)
                      .arg(temperatureAddress)
                      .arg(detail);
       }

       // Aggregate sensor availability; individual flags remain authoritative.
       reading.sensorValid =
           reading.voltageValid || reading.temperatureValid;

       lastCellReadings_.append(reading);
    }

    return lastCellReadings_;
}

BankStatus RxnBmsDataSource::readBankStatus()
{
    BankStatus status;
    status.mode = QStringLiteral("4S CELL BANK");

    // RXN channels begin invalid. Never expose demo defaults as live data.
    status.voltageV = 0.0;
    status.currentA = 0.0;
    status.socPct = 0.0;
    status.sohPct = 0.0;
    status.bmsTemperatureC = 0.0;
    status.batteryTemperatureC = 0.0;

    status.voltageValid = false;
    status.currentValid = false;
    status.socValid = false;
    status.sohValid = false;
    status.bmsTemperatureValid = false;
    status.batteryTemperatureValid = false;

    status.dataFresh = false;
    status.charging = false;
    status.systemState = QStringLiteral("RXN BMS NOT CONNECTED");

    QString openError;
    if (!ensureOpen(&openError)) {
        status.systemState =
            QStringLiteral("RXN LINK ERROR: %1").arg(openError);

        if (lastReportedError_ != openError) {
            qWarning().noquote() << status.systemState;
            lastReportedError_ = openError;
        }
        return status;
    }

    QStringList channelStates;

    // Bank voltage is the sum of all four independently acquired cells.
    // A partial cell set must never be presented as a valid bank voltage.
    bool allFourCellsValid = (lastCellReadings_.size() == 4);
    double calculatedBankVoltage = 0.0;

    for (const BatteryReading &cell : lastCellReadings_) {
        if (!cell.voltageValid || cell.voltageV <= 0.0) {
            allFourCellsValid = false;
            break;
        }

        calculatedBankVoltage += cell.voltageV;
    }

    if (allFourCellsValid) {
        status.voltageV = calculatedBankVoltage;
        status.voltageValid = true;

        channelStates << QStringLiteral("BANK_VOLTAGE=%1 V")
                             .arg(status.voltageV, 0, 'f', 3);

        qInfo().noquote()
            << QStringLiteral("RXN bank voltage: sum of four cells = %1 V")
                   .arg(status.voltageV, 0, 'f', 3);
    } else {
        status.voltageV = 0.0;
        status.voltageValid = false;
        channelStates << QStringLiteral("BANK_VOLTAGE=N/A");
    }


    const auto reportReadError = [this](const QString &message) {
        if (lastReportedError_ != message) {
            qWarning().noquote() << message;
            lastReportedError_ = message;
        }
    };

    // Registers 19 and 20: existing OEM-confirmed current implementation.
    const auto currentResult = protocol_.readRealTimeRegister(
        RxnBmsProtocol::RegBatteryCurrent, 1);
    const auto directionResult = protocol_.readRealTimeRegister(
        RxnBmsProtocol::RegBatteryCurrentDirection, 1);

    if (currentResult.ok && currentResult.data.size() == 1 &&
        directionResult.ok && directionResult.data.size() == 1) {

        const quint8 rawCurrent =
            static_cast<quint8>(currentResult.data.at(0));
        const quint8 direction =
            static_cast<quint8>(directionResult.data.at(0));

        const double magnitudeA =
            static_cast<double>(rawCurrent) * 0.1;

        switch (direction) {
        case 0:
            status.currentA = 0.0;
            status.currentValid = true;
            status.charging = false;
            channelStates << QStringLiteral("CURRENT=STANDBY");
            break;
        case 1:
            status.currentA = magnitudeA;
            status.currentValid = true;
            status.charging = true;
            channelStates << QStringLiteral("CURRENT=CHARGING");
            break;
        case 2:
            status.currentA = -magnitudeA;
            status.currentValid = true;
            status.charging = false;
            channelStates << QStringLiteral("CURRENT=DISCHARGING");
            break;
        default:
            channelStates << QStringLiteral("CURRENT=INVALID_DIRECTION_%1")
                                 .arg(direction);
            break;
        }

        qInfo().noquote()
            << QStringLiteral("RXN current: raw=%1, value=%2 A, direction=%3")
                   .arg(rawCurrent)
                   .arg(status.currentValid
                            ? QString::number(status.currentA, 'f', 1)
                            : QStringLiteral("N/A"))
                   .arg(direction);
    } else {
        const QString error =
            !currentResult.ok
                ? QStringLiteral("RXN register 19 read failed: %1")
                      .arg(currentResult.error)
                : !directionResult.ok
                    ? QStringLiteral("RXN register 20 read failed: %1")
                          .arg(directionResult.error)
                    : QStringLiteral("RXN current registers returned invalid data length");
        reportReadError(error);
        channelStates << QStringLiteral("CURRENT=N/A");
    }

    // Temperature response: ACK + 3-byte body. The utility established
    // raw byte 1 as temperature, with raw=0 invalid and C = raw - 128.
    const auto readTemperature = [this, &reportReadError, &channelStates](
        quint16 address, double *temperatureC, bool *valid,
        const QString &channelName) {

        const auto result = protocol_.readRealTimeRegister(address, 1);

        if (!result.ok || result.data.size() != 1 ||
            result.rawResponse.size() != 4) {
            const QString detail = !result.ok
                ? result.error
                : QStringLiteral("unexpected response/data length: raw=%1, data=%2")
                      .arg(result.rawResponse.size())
                      .arg(result.data.size());

            reportReadError(
                QStringLiteral("RXN %1 register %2 read failed: %3")
                    .arg(channelName)
                    .arg(address)
                    .arg(detail));
            channelStates << QStringLiteral("%1=N/A").arg(channelName);
            return;
        }

        const quint8 raw = static_cast<quint8>(result.data.at(0));
        if (raw == 0) {
            channelStates << QStringLiteral("%1=INVALID_RAW_0").arg(channelName);
            return;
        }

        *temperatureC = static_cast<double>(raw) - 128.0;
        *valid = true;

        channelStates << QStringLiteral("%1=%2 C")
                             .arg(channelName)
                             .arg(*temperatureC, 0, 'f', 1);

        qInfo().noquote()
            << QStringLiteral("RXN temperature: register=%1, raw=%2, value=%3 C, response=%4")
                   .arg(address)
                   .arg(raw)
                   .arg(*temperatureC, 0, 'f', 1)
                   .arg(QString::fromLatin1(result.rawResponse.toHex(' ')));
    };

    readTemperature(
        RxnBmsProtocol::RegBmsTemperature,
        &status.bmsTemperatureC,
        &status.bmsTemperatureValid,
        QStringLiteral("BMS_TEMP"));

    readTemperature(
        RxnBmsProtocol::RegBatteryTemperature,
        &status.batteryTemperatureC,
        &status.batteryTemperatureValid,
        QStringLiteral("BAT_TEMP"));

    // Freshness means at least one supported channel was successfully
    // acquired. It does not mean every bank channel is valid.
    status.dataFresh =
        status.voltageValid ||
        status.currentValid ||
        status.bmsTemperatureValid ||
        status.batteryTemperatureValid;

    status.systemState = status.dataFresh
        ? QStringLiteral("RXN LINK OK · %1").arg(channelStates.join(" · "))
        : QStringLiteral("RXN LINK OK · NO VALID CHANNELS");

    if (status.dataFresh)
        lastReportedError_.clear();

    return status;
}
