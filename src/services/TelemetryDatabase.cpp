#include "TelemetryDatabase.h"
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>
#include <cmath>
#include <limits>

TelemetryDatabase::TelemetryDatabase(QObject *parent, const QString &databasePath)
    : QObject(parent) {
    connectionName_ = QStringLiteral("kraftek_bms_sqlite_%1").arg(
        static_cast<qulonglong>(reinterpret_cast<quintptr>(this)));

    if (!databasePath.trimmed().isEmpty()) {
        path_ = QFileInfo(databasePath).absoluteFilePath();
    } else {
        QString root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        if (root.isEmpty())
            root = QDir::currentPath() + QStringLiteral("/data");

        path_ = root + QStringLiteral("/kraftek_bms.sqlite3");
    }

    if (!QDir().mkpath(QFileInfo(path_).absolutePath())) {
        lastError_ = QStringLiteral("Unable to create database directory");
        return;
    }

    db_ = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName_);
    db_.setDatabaseName(path_);
    ready_ = initialize();
}

TelemetryDatabase::~TelemetryDatabase() {
    if (db_.isValid()) { db_.close(); db_ = QSqlDatabase(); QSqlDatabase::removeDatabase(connectionName_); }
}

bool TelemetryDatabase::initialize() {
    if (!db_.open()) { lastError_ = db_.lastError().text(); return false; }
    QSqlQuery q(db_);
    const QStringList statements = {
        QStringLiteral("PRAGMA foreign_keys=ON"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS telemetry (id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp_utc TEXT NOT NULL, data_source TEXT NOT NULL DEFAULT 'SIMULATOR', bank_voltage_v REAL NOT NULL, bank_current_a REAL NOT NULL, soc_pct REAL, soh_pct REAL, mode TEXT NOT NULL, system_state TEXT NOT NULL, data_quality TEXT NOT NULL, scenario_label TEXT NOT NULL DEFAULT 'Normal')"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS block_readings (id INTEGER PRIMARY KEY AUTOINCREMENT, telemetry_id INTEGER NOT NULL REFERENCES telemetry(id) ON DELETE CASCADE, block_id INTEGER NOT NULL CHECK(block_id BETWEEN 1 AND 4), voltage_v REAL NOT NULL, temperature_c REAL, soc_pct REAL, soh_pct REAL, sensor_valid INTEGER NOT NULL)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS events (id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp_utc TEXT NOT NULL, severity TEXT NOT NULL, event_code TEXT NOT NULL, message TEXT NOT NULL, source TEXT NOT NULL, acknowledged INTEGER NOT NULL DEFAULT 0)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS configuration_audit (id INTEGER PRIMARY KEY AUTOINCREMENT, timestamp_utc TEXT NOT NULL, operator_id TEXT, parameter_key TEXT NOT NULL, old_value TEXT, new_value TEXT, result TEXT NOT NULL, reason TEXT)"),
        QStringLiteral("CREATE TABLE IF NOT EXISTS ai_diagnostics (id INTEGER PRIMARY KEY AUTOINCREMENT, telemetry_id INTEGER NOT NULL REFERENCES telemetry(id) ON DELETE CASCADE, timestamp_utc TEXT NOT NULL, scenario_label TEXT NOT NULL, status TEXT NOT NULL, summary TEXT NOT NULL, ml_class TEXT NOT NULL, statistical_score REAL NOT NULL, ml_score REAL NOT NULL, model_version TEXT NOT NULL DEFAULT 'synthetic-centroid-demo-v1')"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_telemetry_time ON telemetry(timestamp_utc)"),
        QStringLiteral("CREATE INDEX IF NOT EXISTS idx_events_time ON events(timestamp_utc)")
    };
    for (const auto &sql : statements) if (!q.exec(sql)) { lastError_ = q.lastError().text(); return false; }
    // Backward-compatible migration for existing databases created before scenario labels.
    bool hasScenario = false;
    if (!q.exec(QStringLiteral("PRAGMA table_info(telemetry)"))) { lastError_ = q.lastError().text(); return false; }
    while (q.next()) if (q.value(1).toString() == QStringLiteral("scenario_label")) hasScenario = true;
    if (!hasScenario && !q.exec(QStringLiteral("ALTER TABLE telemetry ADD COLUMN scenario_label TEXT NOT NULL DEFAULT 'Normal'"))) { lastError_ = q.lastError().text(); return false; }

    // Backward-compatible migration for source identity.
    bool hasDataSource = false;
    if (!q.exec(QStringLiteral("PRAGMA table_info(telemetry)"))) { lastError_ = q.lastError().text(); return false; }
    while (q.next()) if (q.value(1).toString() == QStringLiteral("data_source")) hasDataSource = true;
    if (!hasDataSource && !q.exec(QStringLiteral("ALTER TABLE telemetry ADD COLUMN data_source TEXT NOT NULL DEFAULT 'SIMULATOR'"))) { lastError_ = q.lastError().text(); return false; }

    // Additive migration for independent channel validity and nullable
    // authoritative values. Existing records and foreign keys are preserved.
    const auto ensureColumn =
        [this](const QString &table,
               const QString &column,
               const QString &definition) -> bool {

            QSqlQuery info(db_);
            if (!info.exec(QStringLiteral("PRAGMA table_info(%1)").arg(table))) {
                lastError_ = info.lastError().text();
                return false;
            }

            bool found = false;
            while (info.next()) {
                if (info.value(1).toString() == column) {
                    found = true;
                    break;
                }
            }

            if (found)
                return true;

            QSqlQuery alter(db_);
            const QString sql =
                QStringLiteral("ALTER TABLE %1 ADD COLUMN %2 %3")
                    .arg(table, column, definition);

            if (!alter.exec(sql)) {
                lastError_ = alter.lastError().text();
                return false;
            }

            return true;
        };

    // Bank-level measurements.
    if (!ensureColumn("telemetry", "bank_voltage_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("telemetry", "bank_current_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("telemetry", "bank_soc_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("telemetry", "bank_soh_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("telemetry", "bank_voltage_value_v", "REAL") ||
        !ensureColumn("telemetry", "bank_current_value_a", "REAL"))
        return false;

    // Individual battery measurements.
    if (!ensureColumn("block_readings", "voltage_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("block_readings", "temperature_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("block_readings", "soc_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("block_readings", "soh_valid",
                      "INTEGER NOT NULL DEFAULT 1") ||
        !ensureColumn("block_readings", "voltage_value_v", "REAL"))
        return false;

    return true;
}

bool TelemetryDatabase::saveSnapshot(
    const QList<BatteryReading> &readings,
    const BankStatus &bank,
    const QString &dataSource,
    const QString &quality,
    const QString &scenario,
    qint64 *snapshotId) {

    if (!ready_) {
        lastError_ = QStringLiteral("Database unavailable");
        return false;
    }

    const auto validPercent = [](bool flag, double value) {
        return flag && std::isfinite(value) &&
               value >= 0.0 && value <= 100.0;
    };

    const bool bankVoltageOk =
        bank.voltageValid && std::isfinite(bank.voltageV);
    const bool bankCurrentOk =
        bank.currentValid && std::isfinite(bank.currentA);
    const bool bankSocOk = validPercent(bank.socValid, bank.socPct);
    const bool bankSohOk = validPercent(bank.sohValid, bank.sohPct);

    if (!db_.transaction()) {
        lastError_ = db_.lastError().text();
        return false;
    }

    QSqlQuery q(db_);
    q.prepare(QStringLiteral(
        "INSERT INTO telemetry("
        "timestamp_utc,data_source,bank_voltage_v,bank_current_a,"
        "soc_pct,soh_pct,mode,system_state,data_quality,scenario_label,"
        "bank_voltage_valid,bank_current_valid,bank_soc_valid,bank_soh_valid,"
        "bank_voltage_value_v,bank_current_value_a"
        ") VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)"));

    q.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    q.addBindValue(dataSource);

    // Legacy NOT NULL columns retain placeholders; validity and nullable
    // value columns are authoritative for new records.
    q.addBindValue(bankVoltageOk ? bank.voltageV : 0.0);
    q.addBindValue(bankCurrentOk ? bank.currentA : 0.0);
    q.addBindValue(bankSocOk ? QVariant(bank.socPct) : QVariant());
    q.addBindValue(bankSohOk ? QVariant(bank.sohPct) : QVariant());
    q.addBindValue(bank.mode);
    q.addBindValue(bank.systemState);
    q.addBindValue(quality);
    q.addBindValue(scenario);

    q.addBindValue(bankVoltageOk ? 1 : 0);
    q.addBindValue(bankCurrentOk ? 1 : 0);
    q.addBindValue(bankSocOk ? 1 : 0);
    q.addBindValue(bankSohOk ? 1 : 0);
    q.addBindValue(bankVoltageOk ? QVariant(bank.voltageV) : QVariant());
    q.addBindValue(bankCurrentOk ? QVariant(bank.currentA) : QVariant());

    if (!q.exec()) {
        lastError_ = q.lastError().text();
        db_.rollback();
        return false;
    }

    const qint64 id = q.lastInsertId().toLongLong();

    QSqlQuery b(db_);
    b.prepare(QStringLiteral(
        "INSERT INTO block_readings("
        "telemetry_id,block_id,voltage_v,temperature_c,soc_pct,soh_pct,"
        "sensor_valid,voltage_valid,temperature_valid,soc_valid,soh_valid,"
        "voltage_value_v"
        ") VALUES(?,?,?,?,?,?,?,?,?,?,?,?)"));

    for (const auto &r : readings) {
        const bool voltageOk =
            r.voltageValid && std::isfinite(r.voltageV);
        const bool temperatureOk =
            r.temperatureValid && std::isfinite(r.temperatureC);
        const bool socOk = validPercent(r.socValid, r.socPct);
        const bool sohOk = validPercent(r.sohValid, r.sohPct);

        b.bindValue(0, id);
        b.bindValue(1, r.id);
        b.bindValue(2, voltageOk ? r.voltageV : 0.0);
        b.bindValue(3, temperatureOk ? QVariant(r.temperatureC) : QVariant());
        b.bindValue(4, socOk ? QVariant(r.socPct) : QVariant());
        b.bindValue(5, sohOk ? QVariant(r.sohPct) : QVariant());
        b.bindValue(6, r.sensorValid ? 1 : 0);
        b.bindValue(7, voltageOk ? 1 : 0);
        b.bindValue(8, temperatureOk ? 1 : 0);
        b.bindValue(9, socOk ? 1 : 0);
        b.bindValue(10, sohOk ? 1 : 0);
        b.bindValue(11, voltageOk ? QVariant(r.voltageV) : QVariant());

        if (!b.exec()) {
            lastError_ = b.lastError().text();
            db_.rollback();
            return false;
        }
    }

    if (!db_.commit()) {
        lastError_ = db_.lastError().text();
        db_.rollback();
        return false;
    }

    if (snapshotId)
        *snapshotId = id;

    lastError_.clear();
    return true;
}

bool TelemetryDatabase::logEvent(const QString &severity, const QString &code,
                                    const QString &message, const QString &source) {
    if (!ready_) {
        lastError_ = QStringLiteral("Database unavailable");
        return false;
    }

    QSqlQuery q(db_);
    q.prepare(QStringLiteral(
        "INSERT INTO events(timestamp_utc,severity,event_code,message,source) VALUES(?,?,?,?,?)"));
    q.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    q.addBindValue(severity);
    q.addBindValue(code);
    q.addBindValue(message);
    q.addBindValue(source);

    if (!q.exec()) {
        lastError_ = q.lastError().text();
        return false;
    }

    lastError_.clear();
    return true;
}

QList<HistoricalEvent> TelemetryDatabase::queryEvents(
    const QDateTime &startUtc,
    const QDateTime &endUtc,
    const QString &severity,
    int limit) {

    QList<HistoricalEvent> rows;

    if (!ready_ || !startUtc.isValid() || !endUtc.isValid() ||
        startUtc > endUtc || limit < 1 || limit > 10000) {
        lastError_ = QStringLiteral(
            "Invalid event history range, limit or database unavailable");
        return rows;
    }

    lastError_.clear();

    // A default-constructed QString is null. Bind a non-null empty
    // string so SQLite evaluates the optional severity filter correctly.
    QString severityFilter = severity.trimmed();
    if (severityFilter.isNull()) {
        severityFilter = QStringLiteral("");
    }

    QSqlQuery q(db_);
    q.prepare(QStringLiteral(
        "SELECT id,timestamp_utc,severity,event_code,message,source,acknowledged "
        "FROM events "
        "WHERE timestamp_utc>=? AND timestamp_utc<=? "
        "AND (?='' OR severity=?) "
        "ORDER BY timestamp_utc DESC,id DESC "
        "LIMIT ?"));

    q.addBindValue(startUtc.toUTC().toString(Qt::ISODateWithMs));
    q.addBindValue(endUtc.toUTC().toString(Qt::ISODateWithMs));
    q.addBindValue(severityFilter);
    q.addBindValue(severityFilter);
    q.addBindValue(limit);

    if (!q.exec()) {
        lastError_ = q.lastError().text();
        return rows;
    }

    while (q.next()) {
        HistoricalEvent event;
        event.id = q.value(0).toLongLong();
        event.timestampUtc = QDateTime::fromString(
            q.value(1).toString(), Qt::ISODateWithMs);

        if (!event.timestampUtc.isValid()) {
            event.timestampUtc = QDateTime::fromString(
                q.value(1).toString(), Qt::ISODate).toUTC();
        }

        event.severity = q.value(2).toString();
        event.eventCode = q.value(3).toString();
        event.message = q.value(4).toString();
        event.source = q.value(5).toString();
        event.acknowledged = q.value(6).toInt() != 0;

        rows.append(event);
    }

    return rows;
}

QList<HistoricalReading> TelemetryDatabase::queryHistory(
    const QDateTime &startUtc,
    const QDateTime &endUtc,
    int batteryId) {

    QList<HistoricalReading> rows;

    if (!ready_ || !startUtc.isValid() || !endUtc.isValid() ||
        startUtc > endUtc || batteryId < 0 || batteryId > 4) {
        lastError_ = QStringLiteral(
            "Invalid history range, battery ID or database unavailable");
        return rows;
    }

    lastError_.clear();

    QSqlQuery q(db_);
    q.prepare(QStringLiteral(
        "SELECT "
        "t.timestamp_utc,t.data_source,"
        "CASE WHEN t.bank_voltage_valid=1 "
        "THEN COALESCE(t.bank_voltage_value_v,t.bank_voltage_v) END,"
        "CASE WHEN t.bank_current_valid=1 "
        "THEN COALESCE(t.bank_current_value_a,t.bank_current_a) END,"
        "CASE WHEN t.bank_soc_valid=1 THEN t.soc_pct END,"
        "CASE WHEN t.bank_soh_valid=1 THEN t.soh_pct END,"
        "b.block_id,"
        "CASE WHEN b.voltage_valid=1 "
        "THEN COALESCE(b.voltage_value_v,b.voltage_v) END,"
        "CASE WHEN b.temperature_valid=1 THEN b.temperature_c END,"
        "CASE WHEN b.soc_valid=1 THEN b.soc_pct END,"
        "CASE WHEN b.soh_valid=1 THEN b.soh_pct END,"
        "b.sensor_valid,"
        "t.bank_voltage_valid,t.bank_current_valid,"
        "t.bank_soc_valid,t.bank_soh_valid,"
        "b.voltage_valid,b.temperature_valid,b.soc_valid,b.soh_valid "
        "FROM telemetry t "
        "LEFT JOIN block_readings b ON b.telemetry_id=t.id "
        "AND (?<>0 AND b.block_id=?) "
        "WHERE t.timestamp_utc>=? AND t.timestamp_utc<=? "
        "ORDER BY t.timestamp_utc ASC"));

    q.addBindValue(batteryId);
    q.addBindValue(batteryId);
    q.addBindValue(startUtc.toUTC().toString(Qt::ISODateWithMs));
    q.addBindValue(endUtc.toUTC().toString(Qt::ISODateWithMs));

    if (!q.exec()) {
        lastError_ = q.lastError().text();
        return rows;
    }

    const double invalidValue =
        std::numeric_limits<double>::quiet_NaN();

    while (q.next()) {
        HistoricalReading r;

        r.timestampUtc =
            QDateTime::fromString(q.value(0).toString(), Qt::ISODateWithMs);
        if (!r.timestampUtc.isValid()) {
            r.timestampUtc =
                QDateTime::fromString(q.value(0).toString(), Qt::ISODate).toUTC();
        }

        r.dataSource = q.value(1).toString();

        r.bankVoltageValid = q.value(12).toInt() != 0;
        r.bankCurrentValid = q.value(13).toInt() != 0;
        r.bankSocValid = q.value(14).toInt() != 0;
        r.bankSohValid = q.value(15).toInt() != 0;

        r.bankVoltageV =
            r.bankVoltageValid ? q.value(2).toDouble() : invalidValue;
        r.bankCurrentA =
            r.bankCurrentValid ? q.value(3).toDouble() : invalidValue;
        r.bankSocPct =
            r.bankSocValid ? q.value(4).toDouble() : invalidValue;
        r.bankSohPct =
            r.bankSohValid ? q.value(5).toDouble() : invalidValue;

        r.batteryId = q.value(6).isNull() ? 0 : q.value(6).toInt();

        r.batteryVoltageValid =
            r.batteryId != 0 && q.value(16).toInt() != 0;
        r.batteryTemperatureValid =
            r.batteryId != 0 && q.value(17).toInt() != 0;
        r.batterySocValid =
            r.batteryId != 0 && q.value(18).toInt() != 0;
        r.batterySohValid =
            r.batteryId != 0 && q.value(19).toInt() != 0;

        r.batteryVoltageV =
            r.batteryVoltageValid ? q.value(7).toDouble() : invalidValue;
        r.batteryTemperatureC =
            r.batteryTemperatureValid ? q.value(8).toDouble() : invalidValue;
        r.batterySocPct =
            r.batterySocValid ? q.value(9).toDouble() : invalidValue;
        r.batterySohPct =
            r.batterySohValid ? q.value(10).toDouble() : invalidValue;

        r.sensorValid =
            r.batteryId != 0 && !q.value(11).isNull() &&
            q.value(11).toInt() != 0;

        rows.push_back(r);
    }

    return rows;
}

bool TelemetryDatabase::saveDiagnostic(qint64 snapshotId, const QString &scenario,
                                       const QString &status, const QString &summary,
                                       const QString &mlClass, double statisticalScore,
                                       double mlScore) {
    if (!ready_ || snapshotId <= 0) {
        lastError_ = QStringLiteral("Invalid database state or snapshot ID");
        return false;
    }

    QSqlQuery q(db_);
    q.prepare(QStringLiteral(
        "INSERT INTO ai_diagnostics(telemetry_id,timestamp_utc,scenario_label,status,summary,ml_class,statistical_score,ml_score) VALUES(?,?,?,?,?,?,?,?)"));
    q.addBindValue(snapshotId);
    q.addBindValue(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
    q.addBindValue(scenario);
    q.addBindValue(status);
    q.addBindValue(summary);
    q.addBindValue(mlClass);
    q.addBindValue(statisticalScore);
    q.addBindValue(mlScore);

    if (!q.exec()) {
        lastError_ = q.lastError().text();
        return false;
    }

    lastError_.clear();
    return true;
}
