#!/usr/bin/env python3
from pathlib import Path
from datetime import datetime
import shutil, sys

root = Path.home() / 'kraftek_bms'
cpp_path = root / 'src/view/MainWindow.cpp'
hdr_path = root / 'src/view/MainWindow.h'
if not cpp_path.is_file() or not hdr_path.is_file():
    sys.exit(f'ERROR: Project files not found under {root}')
cpp, hdr = cpp_path.read_text(), hdr_path.read_text()

old = '''        if (parameter == QStringLiteral("BMS TEMPERATURE")) {
            connect(button, &QPushButton::clicked, this,
                    [this]() { runX3TemperatureTest(70); });
        } else {
            connect(button, &QPushButton::clicked, this,
                    [this, parameter]() {
                        reportUnverifiedRs485Parameter(parameter);
                    });
        }'''
new = '''        if (parameter == QStringLiteral("BMS TEMPERATURE")) {
            connect(button, &QPushButton::clicked, this,
                    [this]() { runX3TemperatureTest(70); });
        } else if (parameter == QStringLiteral("BANK VOLTAGE") ||
                   parameter == QStringLiteral("BANK CURRENT")) {
            connect(button, &QPushButton::clicked, this,
                    [this, parameter]() { runX3BankParameterTest(parameter); });
        } else {
            connect(button, &QPushButton::clicked, this,
                    [this, parameter]() {
                        reportUnverifiedRs485Parameter(parameter);
                    });
        }'''
if cpp.count(old) != 1:
    sys.exit('ERROR: Bank button connection block not found uniquely; no files changed.')
if 'void MainWindow::runX3BankParameterTest(' in cpp or 'runX3BankParameterTest(const QString &parameter);' in hdr:
    sys.exit('ERROR: Bank test patch already appears to be applied.')
anchor = 'void MainWindow::runX3TemperatureTest(int registerAddress)'
if cpp.count(anchor) != 1 or '    void runX3TemperatureTest(int registerAddress);\n' not in hdr:
    sys.exit('ERROR: Worker insertion/declaration anchor missing; no files changed.')

method = r'''void MainWindow::runX3BankParameterTest(const QString &parameter)
{
    const bool voltageTest = parameter == QStringLiteral("BANK VOLTAGE");
    const bool currentTest = parameter == QStringLiteral("BANK CURRENT");
    if (!voltageTest && !currentTest) {
        reportUnverifiedRs485Parameter(parameter);
        return;
    }
    if (shuttingDown_ || rs485Busy_) {
        appendRs485Log("A diagnostic transaction is already running.");
        return;
    }
    if (!rs485PortCombo_ || rs485PortCombo_->currentData().toString().isEmpty()) {
        appendRs485Log("ERROR: Select an available serial port first.");
        return;
    }

    const QString portName = rs485PortCombo_->currentData().toString();
    const bool resumeListening = rs485Listening_;
    if (resumeListening) {
        appendRs485Log("Stopping listener before bank-parameter test.");
        stopRs485Listening(false);
    }
    rs485Busy_ = true;
    updateRs485ListenerControls();
    for (QPushButton *button : findChildren<QPushButton *>("rs485TestButton"))
        button->setEnabled(false);

    appendRs485Log(QStringLiteral("Starting RXN X3 %1 test on %2 at 115200 8N1.")
                       .arg(parameter, portName));

    QThread *worker = QThread::create(
        [this, portName, voltageTest, currentTest, resumeListening]() {
            QStringList results;
            QString error;
            try {
                QSerialPort serial;
                serial.setPortName(portName);
                serial.setBaudRate(QSerialPort::Baud115200);
                serial.setDataBits(QSerialPort::Data8);
                serial.setParity(QSerialPort::NoParity);
                serial.setStopBits(QSerialPort::OneStop);
                serial.setFlowControl(QSerialPort::NoFlowControl);

                if (!serial.open(QIODevice::ReadWrite)) {
                    error = QStringLiteral("Could not open %1: %2")
                                .arg(portName, serial.errorString());
                } else {
                    // Verified diagnostic TX: 48, register, 0,0,0,0,0,85.
                    // Verified RX frame length: four bytes; ACK is byte zero.
                    auto readByteRegister = [&serial, &results](
                        int address, quint8 *value, QString *why) -> bool {
                        QByteArray tx;
                        tx.append(char(48));
                        tx.append(static_cast<char>(address));
                        tx.append(char(0)); tx.append(char(0));
                        tx.append(char(0)); tx.append(char(0));
                        tx.append(char(0)); tx.append(char(85));
                        serial.clear(QSerialPort::Input);
                        if (serial.write(tx) != tx.size() ||
                            !serial.waitForBytesWritten(300)) {
                            *why = QStringLiteral("Register %1 TX failed: %2")
                                       .arg(address).arg(serial.errorString());
                            return false;
                        }
                        QByteArray rx;
                        QElapsedTimer timer;
                        timer.start();
                        while (rx.size() < 4 && timer.elapsed() < 350) {
                            if (serial.bytesAvailable() == 0)
                                serial.waitForReadyRead(50);
                            rx += serial.read(4 - rx.size());
                        }
                        results.append(QStringLiteral("REG %1 | TX: %2 | RX: %3")
                            .arg(address)
                            .arg(QStringLiteral("48 %1 0 0 0 0 0 85").arg(address),
                                 rx.isEmpty() ? QStringLiteral("<no response>")
                                              : QString::fromLatin1(rx.toHex(' ').toUpper())));
                        if (rx.size() != 4) {
                            *why = QStringLiteral("Register %1: received %2 of 4 response bytes.")
                                       .arg(address).arg(rx.size());
                            return false;
                        }
                        const quint8 ack = static_cast<quint8>(rx.at(0));
                        if (ack != 1) {
                            *why = QStringLiteral("Register %1: ACK=%2 (expected 1).")
                                       .arg(address).arg(ack);
                            return false;
                        }
                        *value = static_cast<quint8>(rx.at(1));
                        return true;
                    };

                    if (voltageTest) {
                        quint8 raw = 0;
                        if (readByteRegister(15, &raw, &error)) {
                            results.append(QStringLiteral(
                                "RXN VBAT (register 15): raw=%1 -> %2 V "
                                "(empirical scale 0.1 V/LSB).")
                                .arg(raw).arg(raw * 0.1, 0, 'f', 1));
                            results.append("Compare RXN VBAT with a multimeter; "
                                           "this is the value reported by register 15.");
                        }
                    } else if (currentTest) {
                        quint8 rawCurrent = 0, rawDirection = 0;
                        if (readByteRegister(19, &rawCurrent, &error) &&
                            readByteRegister(20, &rawDirection, &error)) {
                            QString direction;
                            switch (rawDirection) {
                            case 0: direction = "STANDBY"; break;
                            case 1: direction = "CHARGING"; break;
                            case 2: direction = "DISCHARGING"; break;
                            default: direction = QStringLiteral("UNKNOWN (%1)").arg(rawDirection); break;
                            }
                            results.append(QStringLiteral(
                                "RXN IBAT (register 19): raw=%1 -> %2 A (0.1 A/LSB).")
                                .arg(rawCurrent).arg(rawCurrent * 0.1, 0, 'f', 1));
                            results.append(QStringLiteral(
                                "RXN IBAT_DIR (register 20): raw=%1 -> %2.")
                                .arg(rawDirection).arg(direction));
                        }
                    }
                    serial.close();
                }
            } catch (const std::exception &e) {
                error = QStringLiteral("Bank diagnostic exception: %1")
                            .arg(QString::fromLocal8Bit(e.what()));
            } catch (...) {
                error = QStringLiteral("Unknown bank diagnostic worker exception.");
            }

            QMetaObject::invokeMethod(this,
                [this, results, error, resumeListening]() {
                    if (shuttingDown_) return;
                    for (const QString &line : results) appendRs485Log(line);
                    if (!error.isEmpty()) appendRs485Log("ERROR: " + error);
                    rs485Busy_ = false;
                    for (QPushButton *button : findChildren<QPushButton *>("rs485TestButton"))
                        button->setEnabled(true);
                    updateRs485ListenerControls();
                    if (resumeListening && !shuttingDown_) startRs485Listening();
                }, Qt::QueuedConnection);
        });
    rs485Worker_ = worker;
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

'''

new_cpp = cpp.replace(old, new, 1).replace(anchor, method + anchor, 1)
new_hdr = hdr.replace('    void runX3TemperatureTest(int registerAddress);\n',
                      '    void runX3BankParameterTest(const QString &parameter);\n'
                      '    void runX3TemperatureTest(int registerAddress);\n', 1)
stamp = datetime.now().strftime('%Y%m%d_%H%M%S')
for p in (cpp_path, hdr_path):
    shutil.copy2(p, p.with_name(p.name + f'.backup_bank_tests_{stamp}'))
cpp_path.write_text(new_cpp)
hdr_path.write_text(new_hdr)
print('Patch applied successfully.')
print(f'Backups: MainWindow.cpp.backup_bank_tests_{stamp}')
print(f'         MainWindow.h.backup_bank_tests_{stamp}')
print('BANK VOLTAGE: register 15; BANK CURRENT: registers 19 and 20.')
print('SOC and SOH remain unmodified / unverified.')

