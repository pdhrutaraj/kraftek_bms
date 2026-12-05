#include "DashboardController.h"

#include <cmath>
#include <limits>

DashboardController::DashboardController(
    BatteryModel *model,
    std::unique_ptr<IBatteryDataSource> source,
    QObject *parent)
    : QObject(parent),
      model_(model),
      source_(std::move(source)),
      database_()
{
}

QString DashboardController::sourceId() const
{
    return source_ ? source_->sourceId() : QStringLiteral("NO_SOURCE");
}

void DashboardController::refresh()
{
    if (!source_ || !model_)
        return;

    const QString source = sourceId();
    const bool isSimulator = source_->supportsDemoScenarios();

    const auto readings = source_->readBatteries();
    BankStatus s = source_->readBankStatus();

    const auto validPercent = [](bool flag, double value) {
        return flag && std::isfinite(value) && value >= 0.0 && value <= 100.0;
    };

    const bool bankVoltageValid =
        s.voltageValid && std::isfinite(s.voltageV);
    const bool bankCurrentValid =
        s.currentValid && std::isfinite(s.currentA);
    const bool bankSocValid = validPercent(s.socValid, s.socPct);
    const bool bankSohValid = validPercent(s.sohValid, s.sohPct);

    bool seen[5] = {false, false, false, false, false};
    bool anyBatteryChannelValid = false;
    bool allBatteryChannelsValid = true;
    bool allAggregateSensorsValid = true;

    for (const auto &r : readings) {
        if (r.id < 1 || r.id > 4 || seen[r.id])
            continue;

        seen[r.id] = true;

        const bool voltageValid =
            r.voltageValid && std::isfinite(r.voltageV);
        const bool temperatureValid =
            r.temperatureValid && std::isfinite(r.temperatureC);
        const bool socValid = validPercent(r.socValid, r.socPct);
        const bool sohValid = validPercent(r.sohValid, r.sohPct);

        anyBatteryChannelValid =
            anyBatteryChannelValid ||
            voltageValid || temperatureValid || socValid || sohValid;

        if (!voltageValid || !temperatureValid || !socValid || !sohValid)
            allBatteryChannelsValid = false;

        if (!r.sensorValid)
            allAggregateSensorsValid = false;
    }

    const bool dataFresh = s.dataFresh;

    // Bank-level telemetry can be displayed independently of the
    // four battery-block channels. Invalid channels remain NaN/N/A.
    const bool anyBankChannelValid =
        bankVoltageValid || bankCurrentValid ||
        bankSocValid || bankSohValid ||
        (s.bmsTemperatureValid && std::isfinite(s.bmsTemperatureC)) ||
        (s.batteryTemperatureValid && std::isfinite(s.batteryTemperatureC));

    // A valid individual cell channel is also fresh telemetry, even
    // when every bank-level channel failed during this acquisition.
    const bool dataAvailable =
        dataFresh && (anyBankChannelValid || anyBatteryChannelValid);

    // Do not turn a fresh acquisition into a stale one because a channel
    // is invalid. The model receives the original per-channel validity.
    model_->setReadings(readings);

    if (!dataAvailable) {
        const QString state = source + QStringLiteral("|NO_DATA");

        if (lastAcquisitionState_ != state) {
            database_.logEvent(
                QStringLiteral("WARNING"),
                QStringLiteral("TELEMETRY_UNAVAILABLE"),
                source + QStringLiteral(": waiting for fresh battery telemetry"),
                source);
            lastAcquisitionState_ = state;
        }

        emit batteryHealthChanged(false, 0.0, 0, 0.0, 0.0, 0.0, 0, 0);
        emit diagnosticsChanged(
            QStringLiteral("UNAVAILABLE"),
            QStringLiteral("Diagnostics are unavailable because fresh battery telemetry has not been received."),
            0.0);
        emit aiDemoChanged(
            QStringLiteral("N/A"),
            QStringLiteral("NOT RUN"),
            0.0, 0.0, 0.0, -1, -1, QStringList(),
            QStringLiteral("No fresh telemetry. No AI analysis was performed."));

        emit databaseStatusChanged(
            database_.isReady()
                ? source + QStringLiteral(" · WAITING FOR TELEMETRY · ") + database_.databasePath()
                : QStringLiteral("DATABASE ISSUE · ") + database_.lastError());

        const double nan = std::numeric_limits<double>::quiet_NaN();
        emit bankMetricsChanged(
            nan, nan, nan, nan,
            s.systemState, false, s.mode);
        return;
    }

    if (!lastAcquisitionState_.isEmpty() &&
        lastAcquisitionState_ != source + QStringLiteral("|AVAILABLE")) {
        database_.logEvent(
            QStringLiteral("INFO"),
            QStringLiteral("TELEMETRY_RESTORED"),
            source + QStringLiteral(": fresh battery telemetry is available again"),
            source);
    }
    lastAcquisitionState_ = source + QStringLiteral("|AVAILABLE");

    const BatteryHealthSummary health =
        BatteryHealthCalculator::calculate(readings);

    if (health.available)
        s.sohPct = health.bankSohPct;

    emit batteryHealthChanged(
        health.available, health.bankSohPct,
        health.weakestBatteryId, health.weakestSohPct,
        health.weakestVoltageV, health.weakestTemperatureC,
        health.validBatteryCount, health.invalidBatteryCount);

    const bool allFourBatteriesPresent =
        seen[1] && seen[2] && seen[3] && seen[4];

    const bool completeTelemetry =
        allFourBatteriesPresent &&
        allBatteryChannelsValid &&
        bankVoltageValid &&
        bankCurrentValid &&
        bankSocValid &&
        bankSohValid;

    const bool degraded = !allAggregateSensorsValid || !completeTelemetry;
    const QString quality =
        degraded ? QStringLiteral("DEGRADED") : QStringLiteral("VALID");

    const QString scenario =
        isSimulator ? source_->demoScenario() : QStringLiteral("N/A");

    qint64 snapshotId = -1;
    bool stored = false;
    bool aiStored = false;

    if (dataAvailable) {
        stored = database_.saveSnapshot(
            readings, s, source, quality, scenario, &snapshotId);
    }

    const bool runSimulatorDiagnostics =
        isSimulator && completeTelemetry && allAggregateSensorsValid;

    if (runSimulatorDiagnostics) {
        const DiagnosticResult d = diagnostics_.evaluate(readings, s);

        if (stored) {
            aiStored = database_.saveDiagnostic(
                snapshotId, scenario, d.status, d.summary,
                d.mlClass, d.statisticalScore, d.mlScore);
        }

        int validSensorCount = 0;
        int invalidSensorCount = 0;
        for (const auto &reading : readings) {
            if (reading.id < 1 || reading.id > 4)
                continue;
            if (reading.sensorValid)
                ++validSensorCount;
            else
                ++invalidSensorCount;
        }

        emit diagnosticsChanged(d.status, d.summary, d.anomalyScore);
        emit aiDemoChanged(
            scenario, d.mlClass, d.mlScore, d.statisticalScore,
            d.anomalyScore, validSensorCount, invalidSensorCount,
            d.findings, d.summary);

        const QString diagnosticKey =
            scenario + QStringLiteral("|") + d.status +
            QStringLiteral("|") + d.summary;

        if ((!d.findings.isEmpty() ||
             d.mlClass != QStringLiteral("NORMAL")) &&
            diagnosticKey != lastLoggedDiagnostic_) {
            database_.logEvent(
                QStringLiteral("INFO"),
                QStringLiteral("SYNTHETIC_AI_ADVISORY"),
                d.summary,
                QStringLiteral("SIMULATOR/") + d.mlClass);
            lastLoggedDiagnostic_ = diagnosticKey;
        } else if (d.findings.isEmpty() &&
                   d.mlClass == QStringLiteral("NORMAL")) {
            lastLoggedDiagnostic_.clear();
        }
    } else {
        const QString reason = !completeTelemetry
            ? QStringLiteral("Partial telemetry: all four battery blocks and bank channels are required.")
            : QStringLiteral("Aggregate sensor fault present; simulator diagnostics were not run.");

        emit diagnosticsChanged(
            completeTelemetry ? QStringLiteral("NOT RUN")
                              : QStringLiteral("PARTIAL"),
            isSimulator
                ? reason
                : QStringLiteral("The synthetic demo diagnostic model is not applied to this data source."),
            0.0);
        emit aiDemoChanged(
            QStringLiteral("N/A"),
            QStringLiteral("NOT RUN"),
            0.0, 0.0, 0.0, -1, -1, QStringList(),
            isSimulator
                ? reason
                : QStringLiteral("No validated RXN field-data diagnostic model is configured."));
    }

    if (!stored) {
        emit databaseStatusChanged(
            QStringLiteral("DATABASE WRITE ISSUE · ") + database_.lastError());
    } else if (!completeTelemetry) {
        emit databaseStatusChanged(
            source + QStringLiteral(" · PARTIAL TELEMETRY · snapshot #%1 saved · %2")
                .arg(snapshotId).arg(database_.databasePath()));
    } else if (runSimulatorDiagnostics && !aiStored) {
        emit databaseStatusChanged(
            QStringLiteral("TELEMETRY SAVED · AI RESULT NOT SAVED · snapshot #%1")
                .arg(snapshotId));
    } else if (runSimulatorDiagnostics) {
        emit databaseStatusChanged(
            QStringLiteral("SIMULATOR · snapshot #%1 · AI demo result saved · %2")
                .arg(snapshotId).arg(database_.databasePath()));
    } else if (isSimulator && completeTelemetry) {
        emit databaseStatusChanged(
            QStringLiteral("SIMULATOR · snapshot #%1 · diagnostics not run · %2")
                .arg(snapshotId).arg(database_.databasePath()));
    } else {
        emit databaseStatusChanged(
            source + QStringLiteral(" · telemetry snapshot #%1 · %2")
                .arg(snapshotId).arg(database_.databasePath()));
    }

    const double nan = std::numeric_limits<double>::quiet_NaN();
    emit bankMetricsChanged(
        bankVoltageValid ? s.voltageV : nan,
        bankCurrentValid ? s.currentA : nan,
        bankSocValid ? s.socPct : nan,
        health.available ? health.bankSohPct
                         : (bankSohValid ? s.sohPct : nan),
        s.systemState, true, s.mode);
}

void DashboardController::setDisplayMode(const QString &mode)
{
    Q_UNUSED(mode);
    refresh();
}

void DashboardController::setDemoScenario(const QString &scenario)
{
    if (source_ && source_->supportsDemoScenarios()) {
        source_->setDemoScenario(scenario);
        refresh();
    }
}

void DashboardController::setAutomaticCycle(bool enabled)
{
    automaticCycle_ = enabled;

    if (source_ && source_->supportsDemoScenarios())
        source_->setAutomaticCycle(enabled);
}

QList<HistoricalReading> DashboardController::queryHistory(
    const QDateTime &startUtc,
    const QDateTime &endUtc,
    int batteryId)
{
    return database_.queryHistory(startUtc, endUtc, batteryId);
}

QList<HistoricalEvent> DashboardController::queryEvents(
    const QDateTime &startUtc,
    const QDateTime &endUtc,
    const QString &severity,
    int limit)
{
    return database_.queryEvents(startUtc, endUtc, severity, limit);
}
