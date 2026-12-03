#pragma once

#include "../domain/BatteryTypes.h"

#include <QList>
#include <QSet>
#include <QtMath>
#include <limits>

struct BatteryHealthSummary {
    bool available = false;
    double bankSohPct = 0.0;

    int weakestBatteryId = -1;
    double weakestSohPct = 0.0;

    double weakestVoltageV = 0.0;
    bool weakestVoltageValid = false;

    double weakestTemperatureC = 0.0;
    bool weakestTemperatureValid = false;

    int validBatteryCount = 0;
    int invalidBatteryCount = 0;
};

class BatteryHealthCalculator final {
public:
    static BatteryHealthSummary calculate(
        const QList<BatteryReading> &readings)
    {
        BatteryHealthSummary out;
        QSet<int> seenBatteryIds;
        double minimum = std::numeric_limits<double>::max();

        for (const BatteryReading &r : readings) {
            if (r.id < 1 || r.id > 4)
                continue;

            if (seenBatteryIds.contains(r.id))
                continue;
            seenBatteryIds.insert(r.id);

            // SOH is evaluated independently of aggregate sensor status.
            const bool validSoh =
                r.sohValid &&
                qIsFinite(r.sohPct) &&
                r.sohPct >= 0.0 &&
                r.sohPct <= 100.0;

            if (!validSoh) {
                ++out.invalidBatteryCount;
                continue;
            }

            ++out.validBatteryCount;

            if (r.sohPct < minimum) {
                minimum = r.sohPct;
                out.weakestBatteryId = r.id;
                out.weakestSohPct = r.sohPct;

                out.weakestVoltageValid =
                    r.voltageValid && qIsFinite(r.voltageV);
                out.weakestVoltageV = out.weakestVoltageValid
                    ? r.voltageV : 0.0;

                out.weakestTemperatureValid =
                    r.temperatureValid && qIsFinite(r.temperatureC);
                out.weakestTemperatureC = out.weakestTemperatureValid
                    ? r.temperatureC : 0.0;
            }
        }

        if (out.validBatteryCount > 0) {
            out.available = true;
            out.bankSohPct = minimum;
        }

        return out;
    }
};
