#pragma once

#include "binarydocument.h"
#include "calibration.h"

#include <QMainWindow>
#include <QPair>
#include <QSet>
#include <QFileInfo>
#include <QStringList>
#include <QUndoStack>
#include <QVector>

class QLabel;
class QButtonGroup;
class QCheckBox;
class QDoubleSpinBox;
class QLineEdit;
class QMenu;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTableWidgetItem;
class QTreeWidget;
class QTreeWidgetItem;
class QCloseEvent;
class CalibrationPlotWidget;

class MainWindow final : public QMainWindow {
public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    struct ByteUndoChange {
        quint64 offset = 0;
        quint8 before = 0;
        quint8 after = 0;
    };

    using ByteSnapshot = QVector<QPair<quint64, quint8>>;

    void createActions();
    void openBinary();
    void openRecentBinary(const QString &path);
    void openBinaryFile(const QString &path);
    void updateRecentFilesMenu();
    void rememberRecentBinary(const QString &path);
    void splitBinaryFile();
    void mergeBinaryFiles();
    void loadJ7Map();
    bool loadJ7MapFile(const QString &path);
    void loadA2lMap();
    bool loadA2lMapFile(const QString &path);
    void offerMapsForBinary(const QString &binaryPath);
    void offerMapsForDualBinary(const QString &binaryPath,
                                const QVector<QFileInfo> &j7Files,
                                const QVector<QFileInfo> &a2lFiles);
    bool loadDualMapFiles(const QString &firstPath, const QString &secondPath);
    void saveBinary();
    void saveBinaryAs();
    bool maybeSave();
    void rebuildCalibrationTree();
    void showCalibration(QTreeWidgetItem *item);
    void onCellChanged(QTableWidgetItem *item);
    void onFlagCellChanged(QTableWidgetItem *item);
    void onIdentityValueChanged(QLineEdit *value, quint64 address, int length,
                                quint64 binarySegmentOffset);
    void onScalarValueChanged(int value);
    void beginScalarScrub();
    void updateScalarScrub(int value);
    void finishScalarScrub();
    void refreshPlot();
    void setMapView(bool showPlot);
    void writeCalibrationValue(int index, qint64 value);
    void syncTableSelectionToPlot();
    void syncPlotSelectionToTable(QVector<int> indices);
    QVector<int> expandEndpointSelection(QVector<int> indices) const;
    void updateEditControls();
    void applyValueToSelection();
    void changeSelectionValues();
    void interpolateSelection();
    void editPlotPoint(int index, qint64 oldValue);
    bool writeCalibrationValues(const QVector<QPair<int, qint64>> &changes);
    ByteSnapshot captureBytes(QVector<quint64> offsets) const;
    void recordByteChanges(const ByteSnapshot &before);
    void applyByteChanges(const QVector<ByteUndoChange> &changes, bool redo);
    void refreshAfterUndo();
    void updateStatus();
    void updateWindowTitle();
    bool binaryMatchesA2l(const openj7::Calibration &calibration) const;
    quint64 cellOffset(const openj7::Calibration &calibration, int index) const;

    openj7::BinaryDocument document_;
    QUndoStack undoStack_;
    QMenu *recentFilesMenu_ = nullptr;
    QStringList recentBinaryFiles_;
    bool dualBankImage_ = false;
    QVector<openj7::Calibration> dualBankCalibrations_;
    QVector<openj7::Calibration> j7Calibrations_;
    QVector<openj7::Calibration> a2lCalibrations_;
    QVector<openj7::Calibration> visibleCalibrations_;
    QStringList a2lExpectedHashes_;
    QStringList mapWarnings_;
    bool hasJ7Map_ = false;
    bool hasA2lMap_ = false;
    QString binarySha256AtOpen_;

    QTreeWidget *tree_ = nullptr;
    QStackedWidget *viewStack_ = nullptr;
    QWidget *tablePage_ = nullptr;
    QWidget *scalarPage_ = nullptr;
    QWidget *unusedCalibrationPage_ = nullptr;
    QWidget *mapViewBar_ = nullptr;
    QWidget *plotControls_ = nullptr;
    QTableWidget *table_ = nullptr;
    QTableWidget *flagsTable_ = nullptr;
    QTableWidget *identificationTable_ = nullptr;
    CalibrationPlotWidget *plot_ = nullptr;
    QButtonGroup *mapViewGroup_ = nullptr;
    QPushButton *plotViewButton_ = nullptr;
    QPushButton *tableViewButton_ = nullptr;
    QCheckBox *plot3dCheck_ = nullptr;
    QWidget *mapEditBar_ = nullptr;
    QSpinBox *setValueSpin_ = nullptr;
    QDoubleSpinBox *changeAmountSpin_ = nullptr;
    QCheckBox *changePercentCheck_ = nullptr;
    QSlider *risingInterpolationSlider_ = nullptr;
    QSlider *fallingInterpolationSlider_ = nullptr;
    QLabel *risingInterpolationLabel_ = nullptr;
    QLabel *fallingInterpolationLabel_ = nullptr;
    QLabel *selectionInfo_ = nullptr;
    QPushButton *setValueButton_ = nullptr;
    QPushButton *changeValueButton_ = nullptr;
    QPushButton *interpolateButton_ = nullptr;
    QPushButton *editUnusedCalibrationButton_ = nullptr;
    QSlider *sliceSlider_ = nullptr;
    QLabel *sliceLabel_ = nullptr;
    QLabel *details_ = nullptr;
    QLabel *scalarMinimum_ = nullptr;
    QLabel *scalarMaximum_ = nullptr;
    QLabel *scalarPrevious_ = nullptr;
    QSpinBox *scalarCurrent_ = nullptr;
    QProgressBar *scalarProgress_ = nullptr;
    QSpinBox *binaryBase_ = nullptr;
    qint64 scalarLastValue_ = 0;
    ByteSnapshot scalarScrubBefore_;
    qint64 scalarScrubInitialValue_ = 0;
    QVector<int> selectedPointIndices_;
    int activeCalibrationIndex_ = -1;
    int scalarElementIndex_ = -1;
    bool scalarValueAvailable_ = false;
    bool selectionSyncing_ = false;
    bool activeCalibrationEditable_ = false;
    bool scalarScrubActive_ = false;
    bool calibrationUsageKnown_ = false;
    QSet<quint16> referencedCalibrationAddresses_;
    QSet<quint64> editAnywayCalibrationAddresses_;
};
