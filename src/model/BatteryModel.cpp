#include "BatteryModel.h"

#include <QBrush>
#include <QColor>
#include <QtMath>

namespace {
bool validVoltage(const BatteryReading &r)
{
    return r.voltageValid && qIsFinite(r.voltageV);
}

bool validTemperature(const BatteryReading &r)
{
    return r.temperatureValid && qIsFinite(r.temperatureC);
}

bool validSoc(const BatteryReading &r)
{
    return r.socValid && qIsFinite(r.socPct) &&
           r.socPct >= 0.0 && r.socPct <= 100.0;
}

bool validSoh(const BatteryReading &r)
{
    return r.sohValid && qIsFinite(r.sohPct) &&
           r.sohPct >= 0.0 && r.sohPct <= 100.0;
}
}

BatteryModel::BatteryModel(QObject *parent)
    : QAbstractTableModel(parent)
{
    setReadings({});
}

int BatteryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : 4;
}

int BatteryModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant BatteryModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= 4 ||
        index.column() < 0 || index.column() >= ColumnCount)
        return {};

    const auto &r = readings_.at(index.row());
    const bool present = presentIds_.contains(r.id);

    if (role == Qt::DisplayRole) {
        if (index.column() == BatteryColumn)
            return QStringLiteral("BATTERY %1").arg(index.row() + 1);

        if (!present) {
            if (index.column() == StateColumn)
                return QStringLiteral("NO DATA");
            return QStringLiteral("N/A");
        }

        switch (index.column()) {
        case VoltageColumn:
            return validVoltage(r)
                ? QStringLiteral("%1 V").arg(r.voltageV, 0, 'f', 2)
                : QStringLiteral("N/A");
        case TemperatureColumn:
            return validTemperature(r)
                ? QStringLiteral("%1 °C").arg(r.temperatureC, 0, 'f', 1)
                : QStringLiteral("N/A");
        case SocColumn:
            return validSoc(r)
                ? QStringLiteral("%1%").arg(qRound(r.socPct))
                : QStringLiteral("N/A");
        case SohColumn:
            return validSoh(r)
                ? QStringLiteral("%1%").arg(qRound(r.sohPct))
                : QStringLiteral("N/A");
        case StateColumn:
            return r.sensorValid
                ? QStringLiteral("ONLINE")
                : QStringLiteral("SENSOR FAULT");
        default:
            return {};
        }
    }

    if (role == Qt::TextAlignmentRole &&
        index.column() != BatteryColumn)
        return int(Qt::AlignCenter);

    if (role == Qt::ForegroundRole &&
        index.column() == StateColumn) {
        if (!present)
            return QBrush(QColor(QStringLiteral("#94a3b8")));
        return QBrush(r.sensorValid
            ? QColor(QStringLiteral("#4adeb4"))
            : QColor(QStringLiteral("#ff6577")));
    }

    return {};
}

QVariant BatteryModel::headerData(int section,
                                  Qt::Orientation orientation,
                                  int role) const
{
    if (role != Qt::DisplayRole)
        return {};

    if (orientation == Qt::Vertical)
        return section + 1;

    switch (section) {
    case BatteryColumn: return QStringLiteral("BATTERY ID");
    case VoltageColumn: return QStringLiteral("VOLTAGE");
    case TemperatureColumn: return QStringLiteral("TEMPERATURE");
    case SocColumn: return QStringLiteral("STATE OF CHARGE");
    case SohColumn: return QStringLiteral("STATE OF HEALTH");
    case StateColumn: return QStringLiteral("SENSOR STATUS");
    default: return {};
    }
}

void BatteryModel::setReadings(const QList<BatteryReading> &readings)
{
    beginResetModel();

    readings_.clear();
    presentIds_.clear();

    for (int id = 1; id <= 4; ++id) {
        BatteryReading slot;
        slot.id = id;
        slot.voltageValid = false;
        slot.temperatureValid = false;
        slot.socValid = false;
        slot.sohValid = false;
        slot.sensorValid = false;
        readings_.append(slot);
    }

    // First record for each valid physical battery ID is authoritative.
    for (const BatteryReading &r : readings) {
        if (r.id < 1 || r.id > 4 || presentIds_.contains(r.id))
            continue;

        readings_[r.id - 1] = r;
        presentIds_.insert(r.id);
    }

    endResetModel();
}
