#pragma once
#include <QMainWindow>
#include <QList>
#include <QVector>
#include <QPointF>
#include <QDateTime>
#include <QStringList>
#include <QPointer>
#include <atomic>

class QLabel;
class QTableView;
class QTableWidget;
class QProgressBar;
class QStackedWidget;
class QGridLayout;
class QWidget;
class QResizeEvent;
class BatteryModel;
class DashboardController;
class TrendWidget;
class SocSparkline;
class QComboBox;
class QCheckBox;
class QPushButton;
class QDateTimeEdit;
class QPlainTextEdit;
class QThread;

class MainWindow final : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(BatteryModel *model, DashboardController *controller, QWidget *parent = nullptr);
    ~MainWindow() override;
protected:
    void resizeEvent(QResizeEvent *event) override;
private slots:
    void updateMetrics(double voltageV, double currentA, double socPct, double sohPct,
                       const QString &systemState, bool dataFresh, const QString &mode);
    void showPage(int page);
private:
    QWidget *makeMetricCard(const QString &eyebrow, QLabel **value, const QString &unit, const QString &accent);
    QWidget *makeBatteryCard(int index, QLabel **voltage, QLabel **temperature, QLabel **stateOfCharge,
                             QLabel **stateOfHealth, QLabel **status, QProgressBar **socBar,
                             QProgressBar **sohBar);
    QWidget *makeDashboardPage();
    QWidget *makeBatteryPage();
    QWidget *makeAlarmsPage();
    QWidget *makeSystemPage();
    QWidget *makeAiDemoPage();
    QWidget *makeTrendPage();
    QWidget *makeRs485DiagnosticsPage();
    void refreshRs485Diagnostics();
    void startRs485Listening();
    void stopRs485Listening(bool logMessage = true);
    void updateRs485ListenerControls();
    void runX3CellVoltageTest(int cellNumber);
    void runX3BankParameterTest(const QString &parameter);
    void runX3TemperatureTest(int registerAddress);
    void appendRs485Log(const QString &message);
    void reportUnverifiedRs485Parameter(const QString &parameter);
    void updateAiDemo(const QString &scenario, const QString &mlClass,
                      double mlScore, double statisticalScore,
                      double anomalyScore, int validSensorCount, int invalidSensorCount,
                      const QStringList &findings, const QString &summary);
    void updateResponsiveLayout();
    void loadHistory();
    void loadEventHistory();
    BatteryModel *model_;
    DashboardController *controller_;
    QWidget *sidebar_ = nullptr;
    QWidget *telemetryBoxWidget_ = nullptr;
    QWidget *clockBoxWidget_ = nullptr;
    QWidget *sideSectionLabel_ = nullptr;
    QWidget *bankConfigLabel_ = nullptr;
    QWidget *modeNoteLabel_ = nullptr;
    QWidget *classificationLabel_ = nullptr;
    QWidget *brandSubLabel_ = nullptr;
    QWidget *screenSubtitleLabel_ = nullptr;
    QList<QPushButton *> navButtons_;
    QLabel *bankVoltageValue_ = nullptr;
    QLabel *currentValue_ = nullptr;
    QLabel *socValue_ = nullptr;
    QLabel *sohValue_ = nullptr;
    QLabel *systemStateValue_ = nullptr;
    QLabel *telemetryValue_ = nullptr;
    QLabel *clockValue_ = nullptr;
    QLabel *databaseStatusValue_ = nullptr;
    QLabel *diagnosticStatusValue_ = nullptr;
    QLabel *dataSourceStatusValue_ = nullptr;
    QLabel *interfaceStatusValue_ = nullptr;
    QLabel *chargeStatusValue_ = nullptr;
    QLabel *weakestBatteryValue_ = nullptr;
    QLabel *batteryVoltage_[4] = {nullptr, nullptr, nullptr, nullptr};
    QLabel *batteryStatus_[4] = {nullptr, nullptr, nullptr, nullptr};
    QLabel *batteryTemperature_[4] = {nullptr, nullptr, nullptr, nullptr};
    QLabel *batterySoc_[4] = {nullptr, nullptr, nullptr, nullptr};
    QLabel *batterySoh_[4] = {nullptr, nullptr, nullptr, nullptr};
    QProgressBar *batterySocBars_[4] = {nullptr, nullptr, nullptr, nullptr};
    QProgressBar *batterySohBars_[4] = {nullptr, nullptr, nullptr, nullptr};
    QProgressBar *bankSohBar_ = nullptr;
    SocSparkline *bankSocGraph_ = nullptr;
    QVector<double> bankSocHistory_;
    QStackedWidget *pages_ = nullptr;
    TrendWidget *trendWidget_ = nullptr;
    TrendWidget *historyChart_ = nullptr;
    QGridLayout *metricsGrid_ = nullptr;
    QGridLayout *batteryGrid_ = nullptr;
    QGridLayout *lowerGrid_ = nullptr;
    QList<QWidget *> lowerCards_;
    QList<QWidget *> metricCards_;
    QList<QWidget *> batteryCards_;
    QLabel *aiScenarioValue_ = nullptr;
    QLabel *aiClassValue_ = nullptr;
    QLabel *aiScoreValue_ = nullptr;
    QLabel *aiAnomalyScoreValue_ = nullptr;
    QLabel *aiSensorValidityValue_ = nullptr;
    QLabel *aiFindingsValue_ = nullptr;
    QLabel *aiSummaryValue_ = nullptr;
    QComboBox *scenarioCombo_ = nullptr;
    QCheckBox *autoCycleCheck_ = nullptr;
    QDateTimeEdit *historyStart_ = nullptr;
    QDateTimeEdit *historyEnd_ = nullptr;
    QComboBox *historyScope_ = nullptr;
    QComboBox *historyMetric_ = nullptr;
    QLabel *historySummary_ = nullptr;
    QDateTimeEdit *eventStart_ = nullptr;
    QDateTimeEdit *eventEnd_ = nullptr;
    QComboBox *eventSeverity_ = nullptr;
    QTableWidget *eventTable_ = nullptr;
    QLabel *eventSummary_ = nullptr;
    QLabel *rs485StatusValue_ = nullptr;
    QLabel *rs485PortValue_ = nullptr;
    QLabel *rs485MetadataValue_ = nullptr;
    QLabel *rs485SettingsValue_ = nullptr;
    QComboBox *rs485PortCombo_ = nullptr;
    QPlainTextEdit *rs485Output_ = nullptr;
    QPointer<QThread> rs485Worker_;
    QPointer<QThread> rs485ListenerWorker_;

    QPushButton *rs485StartButton_ = nullptr;
    QPushButton *rs485StopButton_ = nullptr;

    std::atomic_bool rs485ListenerStopRequested_{false};

    bool rs485Listening_ = false;
    bool rs485Busy_ = false;
    bool shuttingDown_ = false;

    quint64 rs485ListenerGeneration_ = 0;
};
