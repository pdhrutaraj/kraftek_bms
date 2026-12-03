#include "AlarmEngine.h"

#include <QtMath>

AlarmEngine::AlarmEngine(const AlarmEngineConfig &config)
    : config_(config)
{
}

QList<AlarmRecord> AlarmEngine::evaluate(
    const QList<BatteryReading> &readings,
    const BankStatus &bank) const
{
    QList<AlarmRecord> alarms;

    for (const BatteryReading &r : readings) {

        const bool voltageAvailable =
            r.sensorValid &&
            r.voltageValid &&
            qIsFinite(r.voltageV);

        const bool temperatureAvailable =
            r.sensorValid &&
            r.temperatureValid &&
            qIsFinite(r.temperatureC);

        // Report one sensor fault per battery.
        if (!voltageAvailable || !temperatureAvailable) {
            alarms.append({
                AlarmCode::BatterySensorFault,
                AlarmSeverity::Critical,
                r.id,
                QStringLiteral(
                    "Battery %1 sensor fault or invalid measurement")
                    .arg(r.id)
            });
        }

        // Evaluate voltage independently.
        if (voltageAvailable &&
            r.voltageV < config_.undervoltageThresholdV) {

            alarms.append({
                AlarmCode::BatteryUndervoltage,
                AlarmSeverity::Critical,
                r.id,
                QStringLiteral(
                    "Battery %1 undervoltage: %2 V")
                    .arg(r.id)
                    .arg(r.voltageV, 0, 'f', 2)
            });
        }

        // Evaluate temperature independently.
        if (temperatureAvailable &&
            r.temperatureC > config_.overtemperatureThresholdC) {

            alarms.append({
                AlarmCode::BatteryOvertemperature,
                AlarmSeverity::Critical,
                r.id,
                QStringLiteral(
                    "Battery %1 overtemperature: %2 °C")
                    .arg(r.id)
                    .arg(r.temperatureC, 0, 'f', 1)
            });
        }
    }

    if (!bank.dataFresh) {
        alarms.append({
            AlarmCode::BankDataStale,
            AlarmSeverity::Warning,
            -1,
            QStringLiteral("Battery bank telemetry is stale")
        });
    }

    if (!qIsFinite(bank.voltageV) ||
        !qIsFinite(bank.currentA)) {

        alarms.append({
            AlarmCode::InvalidBankMeasurement,
            AlarmSeverity::Critical,
            -1,
            QStringLiteral(
                "Invalid battery bank voltage or current measurement")
        });
    }

    return alarms;
}
