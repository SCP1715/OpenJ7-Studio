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
class QScrollArea;
class QSlider;
class QSpinBox;
class QStackedWidget;
class QTableWidget;
class QTableWidgetItem;
class QTreeWidget;
class QTreeWidgetItem;
class QCloseEvent;
class CalibrationPlotWidget;
class QSplitter;
class QAction;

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
    void copyCalibrationToClipboard();
    void pasteCalibrationFromClipboard();
    void copyCalibrationAsImage();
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
    void compareFirmwares();
    void setComparisonMode(bool enabled);
    bool loadExternalFirmware(QString *path, openj7::BinaryDocument *document,
                              QVector<openj7::Calibration> *calibrations);
    bool selectExternalMaps(const QString &binaryPath, bool dualBank,
                            QString *firstMapPath, QString *secondMapPath);
    void rebuildComparisonTree();
    void showComparisonCalibration(QTreeWidgetItem *item);
    void syncComparisonSelectionToActiveCalibration();
    void setComparisonMapView(bool showPlot);
    void updateCommandActions();
    void pasteCalibrationFromFile();
    void pasteCalibrationFromCompared();
    void exportCalibrationToCte();
    void importCalibrationFromCte();
    void resampleCalibrationByChain();
    int findCalibrationById(const openj7::Calibration &calibration,
                            const QVector<openj7::Calibration> &candidates,
                            QString *error) const;
    bool calibrationTypesMatch(const openj7::Calibration &target,
                               const openj7::Calibration &source,
                               QString *error) const;
    bool transferCalibration(const openj7::Calibration &target,
                             const openj7::Calibration &source,
                             const openj7::BinaryDocument &sourceDocument,
                             bool sourceIsDualBank,
                             const QVector<int> &selectedCells = {});
    bool externalCellOffset(const openj7::Calibration &calibration, int index,
                            const openj7::BinaryDocument &document,
                            quint64 *offset) const;
    bool sourceCalibrationMatchesBinary(const openj7::Calibration &calibration,
                                        const openj7::BinaryDocument &document,
                                        bool dualBank) const;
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
    void writeCalibrationValue(int index, double value);
    void syncTableSelectionToPlot();
    void syncPlotSelectionToTable(QVector<int> indices);
    QVector<int> expandEndpointSelection(QVector<int> indices) const;
    void updateEditControls();
    void applyValueToSelection();
    void changeSelectionValues();
    void interpolateSelection();
    void editPlotPoint(int index, double oldValue);
    bool writeCalibrationValues(const QVector<QPair<int, double>> &changes);
    bool writeCalibrationRawValues(const QVector<QPair<int, qint64>> &changes);
    ByteSnapshot captureBytes(QVector<quint64> offsets) const;
    void recordByteChanges(const ByteSnapshot &before);
    void applyByteChanges(const QVector<ByteUndoChange> &changes, bool redo);
    void refreshAfterUndo();
    void updateStatus();
    void updateWindowTitle();
    bool binaryMatchesA2l(const openj7::Calibration &calibration) const;
    quint64 cellOffset(const openj7::Calibration &calibration, int index) const;

    openj7::BinaryDocument document_;
    openj7::BinaryDocument comparisonDocument_;
    QUndoStack undoStack_;
    QMenu *recentFilesMenu_ = nullptr;
    QStringList recentBinaryFiles_;
    bool dualBankImage_ = false;
    QVector<openj7::Calibration> dualBankCalibrations_;
    QVector<openj7::Calibration> j7Calibrations_;
    QVector<openj7::Calibration> a2lCalibrations_;
    QVector<openj7::Calibration> visibleCalibrations_;
    QVector<openj7::Calibration> comparisonCalibrations_;
    QStringList a2lExpectedHashes_;
    QStringList mapWarnings_;
    bool hasJ7Map_ = false;
    bool hasA2lMap_ = false;
    QString binarySha256AtOpen_;

    QTreeWidget *tree_ = nullptr;
    QTreeWidget *comparisonTree_ = nullptr;
    QSplitter *mainSplitter_ = nullptr;
    QSplitter *primarySplitter_ = nullptr;
    QSplitter *comparisonSplitter_ = nullptr;
    QWidget *comparisonPanel_ = nullptr;
    QLabel *comparisonDetails_ = nullptr;
    QStackedWidget *comparisonViewStack_ = nullptr;
    QWidget *comparisonMapPage_ = nullptr;
    QWidget *comparisonMapViewBar_ = nullptr;
    QWidget *comparisonPlotControls_ = nullptr;
    QWidget *comparisonScalarPage_ = nullptr;
    QLabel *comparisonScalarMinimum_ = nullptr;
    QLabel *comparisonScalarMaximum_ = nullptr;
    QLabel *comparisonScalarPrevious_ = nullptr;
    QLabel *comparisonScalarCurrent_ = nullptr;
    QProgressBar *comparisonScalarProgress_ = nullptr;
    QSlider *comparisonSliceSlider_ = nullptr;
    QLabel *comparisonSliceLabel_ = nullptr;
    QCheckBox *comparisonPlot3dCheck_ = nullptr;
    QPushButton *comparisonPlotViewButton_ = nullptr;
    QPushButton *comparisonTableViewButton_ = nullptr;
    CalibrationPlotWidget *comparisonPlot_ = nullptr;
    QTableWidget *comparisonTable_ = nullptr;
    QTableWidget *comparisonFlagsTable_ = nullptr;
    QTableWidget *comparisonIdentificationTable_ = nullptr;
    QStackedWidget *viewStack_ = nullptr;
    QWidget *tablePage_ = nullptr;
    QWidget *scalarPage_ = nullptr;
    QWidget *unusedCalibrationPage_ = nullptr;
    QWidget *mapViewBar_ = nullptr;
    QWidget *plotControls_ = nullptr;
    QScrollArea *mapEditScrollArea_ = nullptr;
    QTableWidget *table_ = nullptr;
    QTableWidget *flagsTable_ = nullptr;
    QTableWidget *identificationTable_ = nullptr;
    CalibrationPlotWidget *plot_ = nullptr;
    QButtonGroup *mapViewGroup_ = nullptr;
    QPushButton *plotViewButton_ = nullptr;
    QPushButton *tableViewButton_ = nullptr;
    QCheckBox *plot3dCheck_ = nullptr;
    QWidget *mapEditBar_ = nullptr;
    QDoubleSpinBox *setValueSpin_ = nullptr;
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
    QAction *compareAction_ = nullptr;
    QAction *exportCalibrationAction_ = nullptr;
    QAction *importCalibrationAction_ = nullptr;
    QAction *pasteFromFileAction_ = nullptr;
    QAction *pasteFromComparedAction_ = nullptr;
    QAction *resampleCalibrationAction_ = nullptr;
    QString comparisonBinaryPath_;
    qint64 scalarLastValue_ = 0;
    ByteSnapshot scalarScrubBefore_;
    qint64 scalarScrubInitialValue_ = 0;
    QVector<int> selectedPointIndices_;
    int activeCalibrationIndex_ = -1;
    int comparisonCalibrationIndex_ = -1;
    int comparisonPreviousWidth_ = 0;
    int scalarElementIndex_ = -1;
    bool scalarValueAvailable_ = false;
    bool selectionSyncing_ = false;
    bool activeCalibrationEditable_ = false;
    bool scalarScrubActive_ = false;
    bool calibrationUsageKnown_ = false;
    bool comparisonMode_ = false;
    bool comparisonDualBankImage_ = false;
    QSet<quint16> referencedCalibrationAddresses_;
    QSet<quint64> editAnywayCalibrationAddresses_;
};
