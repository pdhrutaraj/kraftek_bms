#pragma once
#include <QString>
#include <QDateTime>

// Telemetry structures for the specified 48 V lead-acid cranking bank.
// Values from SimulatedDataSource are illustrative only.
struct BatteryReading {
    int id = 1;                  // B1..B4, each nominally 12 V / 180 Ah
    double voltageV = 12.60;
    double temperatureC = 25.0;  // external NTC at battery terminal lug
    double socPct = 92.0;
    double sohPct = 98.0;

    // Independent validity for each telemetry channel.
    // Defaults preserve existing simulator behaviour.
    bool voltageValid = true;
    bool temperatureValid = true;
    bool socValid = true;
    bool sohValid = true;

    // Aggregate sensor fault indicator.
    bool sensorValid = true;
    QDateTime timestamp = QDateTime::currentDateTime();
};

struct BankStatus {
    QString mode = QStringLiteral("48 V Series");
    double voltageV = 50.40;
    // Demo convention: positive = charging, negative = discharge/cranking.
    double currentA = 35.0;
    double socPct = 92.0;
    double sohPct = 98.0;

    // Independent validity for each bank-level measurement.
    // Defaults preserve existing simulator behaviour.
    bool voltageValid = true;
    bool currentValid = true;
    bool socValid = true;
    bool sohValid = true;

    // RXN temperature channels are bank-level until their physical
    // sensor-to-battery mapping is confirmed.
    double bmsTemperatureC = 0.0;
    double batteryTemperatureC = 0.0;
    bool bmsTemperatureValid = false;
    bool batteryTemperatureValid = false;

    // Acquisition freshness is independent of channel validity.
    bool dataFresh = true;
    bool charging = true;
    QString systemState = QStringLiteral("NORMAL");
};
