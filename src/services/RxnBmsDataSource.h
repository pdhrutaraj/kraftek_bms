#pragma once

#include "../interfaces/IBatteryDataSource.h"
#include "RxnBmsProtocol.h"

#include <QString>

class RxnBmsDataSource final : public IBatteryDataSource {
public:
    explicit RxnBmsDataSource(
        const QString &portName = QStringLiteral("/dev/ttyUSB0"));

    QList<BatteryReading> readBatteries() override;
    BankStatus readBankStatus() override;

    QString sourceId() const override {
        return QStringLiteral("RXN_BMS");
    }

    bool supportsDemoScenarios() const override {
        return false;
    }

    QString demoScenario() const override {
        return QStringLiteral("N/A");
    }

private:
    bool ensureOpen(QString *error);

    QString portName_;
    QString lastReportedError_;
    RxnBmsProtocol protocol_;
    QList<BatteryReading> lastCellReadings_;
};
