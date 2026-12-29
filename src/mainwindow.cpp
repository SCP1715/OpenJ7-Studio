#include "mainwindow.h"

#include "calibrationplotwidget.h"
#include "calibrationmapreader.h"
#include "calibrationresampler.h"
#include "calibrationusagescanner.h"

#include <QAction>
#include <QButtonGroup>
#include <QColor>
#include <QCheckBox>
#include <QComboBox>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHash>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QPainter>
#include <QPolygonF>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QSignalBlocker>
#include <QSet>
#include <QSpinBox>
#include <QSlider>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QStyle>
#include <QTableWidget>
#include <QToolBar>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>
#include <QWidget>
#include <QTextCodec>
#include <QUndoCommand>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>

namespace {

class CallbackUndoCommand final : public QUndoCommand {
public:
    CallbackUndoCommand(QString text, std::function<void(bool)> apply)
        : apply_(std::move(apply))
    {
        setText(std::move(text));
    }

    void undo() override
    {
        apply_(false);
    }

    void redo() override
    {
        if (skipFirstRedo_) {
            skipFirstRedo_ = false;
            return;
        }
        apply_(true);
    }

private:
    std::function<void(bool)> apply_;
    bool skipFirstRedo_ = true;
};

QVector<quint64> physicalCellOffsets(quint64 offset, int width,
                                     openj7::StorageKind storage)
{
    QVector<quint64> offsets{offset};
    if (storage == openj7::StorageKind::UInt16Separated)
        offsets.append(offset + 0x100u);
    else if (width == 2)
        offsets.append(offset + 1u);
    return offsets;
}

bool indicesFormGridLine(const QVector<int> &indices, int columns)
{
    if (indices.size() < 2 || columns <= 0)
        return false;
    const int firstRow = indices.first() / columns;
    const int firstColumn = indices.first() % columns;
    const int lastRow = indices.last() / columns;
    const int lastColumn = indices.last() % columns;
    const int rowDelta = lastRow - firstRow;
    const int columnDelta = lastColumn - firstColumn;
    const int scale = qMax(qAbs(rowDelta), qAbs(columnDelta));
    if (scale == 0)
        return false;

    for (const int index : indices) {
        const int rowDeltaAtPoint = index / columns - firstRow;
        const int columnDeltaAtPoint = index % columns - firstColumn;
        const int cross = rowDeltaAtPoint * columnDelta
            - columnDeltaAtPoint * rowDelta;
        if (qAbs(cross) > scale)
            return false;
    }
    return true;
}

class InterpolationPreviewWidget final : public QWidget {
public:
    explicit InterpolationPreviewWidget(QWidget *parent = nullptr)
        : QWidget(parent)
    {
        setMinimumSize(118, 56);
        setToolTip(QStringLiteral(
            "Синяя линия — спад, красная — рост. 100% соответствует прямой интерполяции."));
    }

    void setCoefficients(int rising, int falling)
    {
        rising_ = rising;
        falling_ = falling;
        update();
    }

    void setShowPoints(bool enabled)
    {
        showPoints_ = enabled;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.fillRect(rect(), QColor(248, 248, 248));
        const QRectF area = QRectF(rect()).adjusted(3, 3, -4, -4);
        painter.setPen(QPen(QColor(120, 120, 120), 1));
        painter.drawRect(area);
        painter.setPen(QPen(QColor(190, 190, 190), 1, Qt::DotLine));
        painter.drawLine(area.left(), area.center().y(), area.right(), area.center().y());
        painter.drawLine(area.center().x(), area.top(), area.center().x(), area.bottom());

        QPolygonF risingCurve;
        QPolygonF fallingCurve;
        constexpr int sampleCount = 24;
        for (int sample = 0; sample <= sampleCount; ++sample) {
            const qreal fraction = sample / static_cast<qreal>(sampleCount);
            const qreal risingExponent = 100.0 / qMax(1, rising_);
            const qreal fallingExponent = 100.0 / qMax(1, falling_);
            const qreal rising = std::pow(fraction, risingExponent);
            const qreal falling = std::pow(fraction, fallingExponent);
            risingCurve.append(QPointF(area.left() + fraction * area.width(),
                                       area.bottom() - rising * area.height()));
            fallingCurve.append(QPointF(area.left() + fraction * area.width(),
                                        area.top() + falling * area.height()));
        }
        painter.setPen(QPen(QColor(20, 70, 220), 2));
        painter.drawPolyline(fallingCurve);
        painter.setPen(QPen(QColor(225, 45, 45), 2));
        painter.drawPolyline(risingCurve);
        if (showPoints_) {
            painter.setBrush(QColor(30, 30, 30));
            painter.setPen(Qt::NoPen);
            for (int sample = 0; sample <= sampleCount; sample += 3) {
                painter.drawEllipse(risingCurve.at(sample), 1.5, 1.5);
                painter.drawEllipse(fallingCurve.at(sample), 1.5, 1.5);
            }
        }
    }

private:
    int rising_ = 100;
    int falling_ = 100;
    bool showPoints_ = false;
};

class InteractiveProgressBar final : public QProgressBar {
public:
    using InteractionHandler = std::function<void()>;
    using ValueHandler = std::function<void(int)>;

    explicit InteractiveProgressBar(QWidget *parent = nullptr)
        : QProgressBar(parent)
    {
        setToolTip(QStringLiteral("Щёлкните или перетащите, чтобы изменить значение"));
    }

    void setInteractionHandlers(InteractionHandler begin, ValueHandler update,
                                InteractionHandler finish)
    {
        beginHandler_ = std::move(begin);
        valueHandler_ = std::move(update);
        finishHandler_ = std::move(finish);
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), Qt::white);
        const QRect border = rect().adjusted(0, 0, -1, -1);
        painter.setPen(QColor(70, 70, 70));
        painter.setBrush(Qt::NoBrush);
        painter.drawRect(border);

        const QRect interior = border.adjusted(1, 1, -1, -1);
        const int range = maximum() - minimum();
        if (range <= 0 || interior.height() <= 0)
            return;

        qreal fraction = qBound<qreal>(0.0,
            (value() - minimum()) / static_cast<qreal>(range), 1.0);
        if (invertedAppearance())
            fraction = 1.0 - fraction;
        const int fillHeight = qRound(fraction * interior.height());
        if (fillHeight <= 0)
            return;
        const int top = invertedAppearance()
            ? interior.top() : interior.bottom() - fillHeight + 1;
        painter.fillRect(QRect(interior.left(), top, interior.width(), fillHeight),
                         QColor(0, 181, 43));
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        if (event->button() != Qt::LeftButton || !isEnabled()) {
            QProgressBar::mousePressEvent(event);
            return;
        }
        dragging_ = true;
        if (beginHandler_)
            beginHandler_();
        setValueAt(event->pos().y());
        event->accept();
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        if (dragging_ && (event->buttons() & Qt::LeftButton)) {
            setValueAt(event->pos().y());
            event->accept();
            return;
        }
        QProgressBar::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        if (dragging_ && event->button() == Qt::LeftButton) {
            setValueAt(event->pos().y());
            dragging_ = false;
            if (finishHandler_)
                finishHandler_();
            event->accept();
            return;
        }
        QProgressBar::mouseReleaseEvent(event);
    }

private:
    void setValueAt(int y)
    {
        const int range = maximum() - minimum();
        const QRect area = rect().adjusted(2, 2, -2, -2);
        if (range <= 0 || area.height() <= 1 || !valueHandler_)
            return;

        const qreal position = qBound<qreal>(0.0,
            (y - area.top()) / static_cast<qreal>(area.height() - 1), 1.0);
        qreal fraction = 1.0 - position;
        if (invertedAppearance())
            fraction = 1.0 - fraction;
        valueHandler_(minimum() + qRound(fraction * range));
    }

    InteractionHandler beginHandler_;
    ValueHandler valueHandler_;
    InteractionHandler finishHandler_;
    bool dragging_ = false;
};

QVector<QFileInfo> findMapCandidates(const QStringList &directories,
                                     const QStringList &nameFilters)
{
    QVector<QFileInfo> candidates;
    QSet<QString> seen;
    for (const QString &directory : directories) {
        const QFileInfo dirInfo(directory);
        if (!dirInfo.isDir())
            continue;
        QDir dir(dirInfo.absoluteFilePath());
        const auto files = dir.entryInfoList(nameFilters, QDir::Files | QDir::Readable,
                                             QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo &file : files) {
            const QString path = file.canonicalFilePath().isEmpty()
                ? file.absoluteFilePath() : file.canonicalFilePath();
            const QString key = QDir::cleanPath(path).toCaseFolded();
            if (seen.contains(key))
                continue;
            seen.insert(key);
            candidates.append(file);
        }
    }
    return candidates;
}

void populateMapCombo(QComboBox *combo, const QVector<QFileInfo> &files,
                      const QString &binaryPath)
{
    combo->addItem(QStringLiteral("Не открывать карту"), QString());
    const QFileInfo binaryInfo(binaryPath);
    int preferredIndex = -1;
    for (const QFileInfo &file : files) {
        const QString path = file.absoluteFilePath();
        const int index = combo->count();
        combo->addItem(QStringLiteral("%1  —  %2").arg(file.fileName(), file.absolutePath()), path);
        combo->setItemData(index, path, Qt::ToolTipRole);
        if (file.absolutePath().compare(binaryInfo.absolutePath(), Qt::CaseInsensitive) == 0
            && file.completeBaseName().compare(binaryInfo.completeBaseName(),
                                               Qt::CaseInsensitive) == 0)
            preferredIndex = index;
    }
    if (preferredIndex >= 0)
        combo->setCurrentIndex(preferredIndex);
    else if (files.size() == 1)
        combo->setCurrentIndex(1);
}

void populateAnyMapCombo(QComboBox *combo, const QVector<QFileInfo> &j7Files,
                         const QVector<QFileInfo> &a2lFiles)
{
    combo->addItem(QStringLiteral("Не выбрана"), QString());
    for (const QFileInfo &file : j7Files) {
        const QString path = file.absoluteFilePath();
        const int index = combo->count();
        combo->addItem(QStringLiteral("%1  (.j7)  —  %2")
                           .arg(file.fileName(), file.absolutePath()), path);
        combo->setItemData(index, path, Qt::ToolTipRole);
    }
    for (const QFileInfo &file : a2lFiles) {
        const QString path = file.absoluteFilePath();
        const int index = combo->count();
        combo->addItem(QStringLiteral("%1  (A2L)  —  %2")
                           .arg(file.fileName(), file.absolutePath()), path);
        combo->setItemData(index, path, Qt::ToolTipRole);
    }
    if (combo->count() == 2)
        combo->setCurrentIndex(1);
}

openj7::MapReadResult readCalibrationMap(const QString &path)
{
    const QFileInfo fileInfo(path);
    if (fileInfo.suffix().compare(QStringLiteral("j7"), Qt::CaseInsensitive) == 0)
        return openj7::CalibrationMapReader::readJ7(path);
    if (fileInfo.suffix().compare(QStringLiteral("a2l"), Qt::CaseInsensitive) == 0)
        return openj7::CalibrationMapReader::readA2l(path);

    openj7::MapReadResult result;
    result.error = QStringLiteral("Поддерживаются только карты .j7 и A2L.");
    return result;
}

bool writeFileAtomically(const QString &path, const QByteArray &bytes, QString *error)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    if (file.write(bytes) != bytes.size()) {
        if (error)
            *error = file.errorString();
        file.cancelWriting();
        return false;
    }
    if (!file.commit()) {
        if (error)
            *error = file.errorString();
        return false;
    }
    return true;
}

enum class CalibrationGlyph {
    Scalar,
    Vector,
    Matrix,
    Surface
};

QIcon calibrationIcon(CalibrationGlyph glyph)
{
    QPixmap pixmap(18, 18);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(QColor(70, 70, 70), 1));
    painter.setBrush(QColor(250, 250, 250));
    painter.drawRect(QRect(1, 1, 15, 15));

    if (glyph == CalibrationGlyph::Scalar) {
        painter.setPen(QPen(QColor(0, 76, 128), 1.2));
        painter.setBrush(QColor(220, 236, 247));
        painter.drawRoundedRect(QRect(4, 3, 10, 12), 1.5, 1.5);
        painter.setPen(QPen(QColor(0, 76, 128), 1));
        painter.drawLine(6, 6, 12, 6);
        painter.drawLine(6, 9, 12, 9);
        painter.drawLine(6, 12, 10, 12);
    } else if (glyph == CalibrationGlyph::Vector) {
        painter.setPen(QPen(QColor(0, 76, 128), 1.5));
        QPolygonF line;
        line << QPointF(3, 13) << QPointF(6, 9)
             << QPointF(9, 11) << QPointF(13, 4);
        painter.drawPolyline(line);
        painter.setBrush(QColor(218, 73, 58));
        for (const QPointF &point : {QPointF(3, 13), QPointF(6, 9),
                                     QPointF(9, 11), QPointF(13, 4)})
            painter.drawEllipse(point, 1.2, 1.2);
    } else if (glyph == CalibrationGlyph::Matrix) {
        const QColor colors[] = {QColor(70, 190, 218), QColor(90, 215, 130),
                                 QColor(250, 214, 72), QColor(245, 112, 78)};
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                painter.setBrush(colors[(row + column * 2) % 4]);
                painter.drawRect(3 + column * 4, 3 + row * 4, 4, 4);
            }
        }
    } else {
        QPolygonF leftFace;
        leftFace << QPointF(3, 10) << QPointF(7, 6) << QPointF(7, 13) << QPointF(3, 15);
        QPolygonF topFace;
        topFace << QPointF(3, 10) << QPointF(8, 3) << QPointF(15, 5) << QPointF(7, 6);
        QPolygonF rightFace;
        rightFace << QPointF(7, 6) << QPointF(15, 5) << QPointF(15, 11) << QPointF(7, 13);
        painter.setBrush(QColor(61, 190, 216));
        painter.drawPolygon(leftFace);
        painter.setBrush(QColor(101, 218, 112));
        painter.drawPolygon(topFace);
        painter.setBrush(QColor(247, 185, 65));
        painter.drawPolygon(rightFace);
        painter.setPen(QPen(QColor(40, 55, 55), 0.8));
        painter.drawLine(QPointF(5, 8), QPointF(5, 14));
        painter.drawLine(QPointF(9, 4), QPointF(9, 12));
        painter.drawLine(QPointF(12, 4), QPointF(12, 12));
        painter.drawLine(QPointF(4, 11), QPointF(14, 8));
    }
    return QIcon(pixmap);
}

QIcon calibrationIcon(const openj7::Calibration &calibration)
{
    if (calibration.recordKind != openj7::CalibrationRecordKind::Numeric)
        return {};
    if (calibration.rows == 1 && calibration.columns == 1)
        return calibrationIcon(CalibrationGlyph::Scalar);
    if (calibration.rows == 1 && calibration.columns > 1)
        return calibrationIcon(CalibrationGlyph::Vector);
    if (calibration.rows > 1 && calibration.columns > 1) {
        if (!calibration.xAxisLabel.isEmpty() && !calibration.yAxisLabel.isEmpty()
            && !calibration.valueAxisLabel.isEmpty())
            return calibrationIcon(CalibrationGlyph::Surface);
        return calibrationIcon(CalibrationGlyph::Matrix);
    }
    return {};
}

void appendOpenJ7BinaryIdentification(QVector<openj7::Calibration> &calibrations,
                                      const QByteArray &bytes)
{
    const QByteArray ctpSignature("I666X13J7.2\0", 12);
    const QByteArray openOltSignature("I666X13\0", 8);
    const QByteArray identityHeader = QByteArray::fromHex("80F110615A800092F1105A91");
    constexpr int signatureOffset = 0x6002;
    constexpr int openOltSignatureOffset = 0x8042;
    constexpr int identityHeaderOffset = 0xBE52;
    constexpr int identityPageEnd = 0xBEFE;
    if (bytes.size() <= identityPageEnd)
        return;

    const bool hasCtpSignature = bytes.mid(signatureOffset, ctpSignature.size())
        == ctpSignature;
    const bool hasOpenOltSignature = bytes.mid(openOltSignatureOffset,
                                                openOltSignature.size()) == openOltSignature;
    const bool hasIdentityHeader = bytes.mid(identityHeaderOffset, identityHeader.size())
        == identityHeader;
    if (!hasCtpSignature && !hasOpenOltSignature && !hasIdentityHeader)
        return;

    const int firstIndex = calibrations.size();
    calibrations.resize(firstIndex + 2);
    openj7::Calibration &serviceData = calibrations[firstIndex];
    serviceData.name = QStringLiteral("Служебные строки BIN");
    serviceData.identifier = QStringLiteral("OpenJ7_BIN_ServiceData");
    serviceData.path.append(QStringLiteral("Данные BIN"));
    serviceData.recordKind = openj7::CalibrationRecordKind::Identification;
    serviceData.valuesEditable = true;
    serviceData.identificationFields.reserve(4);
    serviceData.identificationFields.append(
        {QStringLiteral("Маркер CTP"), 0x6002u, 12, false});
    serviceData.identificationFields.append(
        {QStringLiteral("Идентификатор прошивки"), 0x6020u, 8, false});
    serviceData.identificationFields.append(
        {QStringLiteral("Дата сборки"), 0x6030u, 10, false});
    serviceData.identificationFields.append(
        {QStringLiteral("Идентификатор OpenOLT"), 0x8042u, 8, false});

    openj7::Calibration &identityData = calibrations[firstIndex + 1];
    identityData.name = QStringLiteral("Идентификационные данные 2");
    identityData.identifier = QStringLiteral("OpenJ7_BIN_Identification2");
    identityData.path.append(QStringLiteral("Данные BIN"));
    identityData.recordKind = openj7::CalibrationRecordKind::Identification;
    identityData.valuesEditable = true;
    identityData.identificationFields.reserve(5);
    identityData.identificationFields.append(
        {QStringLiteral("VIN"), 0xBEC8u, 19, false});
    identityData.identificationFields.append(
        {QStringLiteral("Код ремонтной организации"), 0xBEDCu, 7, false});
    identityData.identificationFields.append(
        {QStringLiteral("Номер кузова"), 0xBEE4u, 7, false});
    identityData.identificationFields.append(
        {QStringLiteral("Номер двигателя"), 0xBEECu, 7, false});
    identityData.identificationFields.append(
        {QStringLiteral("Дата изготовления"), 0xBEF4u, 10, false});
}

}

namespace {

constexpr int kCalibrationIndexRole = Qt::UserRole + 1;
constexpr int kCellOffsetRole = Qt::UserRole + 2;
constexpr int kCellWidthRole = Qt::UserRole + 3;
constexpr int kCellStorageRole = Qt::UserRole + 4;
constexpr int kCellPreviousTextRole = Qt::UserRole + 5;
constexpr int kFlagAddressRole = Qt::UserRole + 6;
constexpr int kFlagBitRole = Qt::UserRole + 7;
constexpr int kTablePage = 0;
constexpr int kScalarPage = 1;
constexpr int kFlagsPage = 2;
constexpr int kIdentificationPage = 3;
constexpr int kUnusedCalibrationPage = 4;
constexpr int kMaximumRecentBinaryFiles = 10;
const QString kRecentBinaryFilesKey = QStringLiteral("recentBinaryFiles");

QString storageName(openj7::StorageKind storage)
{
    using openj7::StorageKind;
    switch (storage) {
    case StorageKind::UInt8: return QStringLiteral("uint8");
    case StorageKind::Int8: return QStringLiteral("int8");
    case StorageKind::UInt16LittleEndian: return QStringLiteral("uint16 LE");
    case StorageKind::Int16LittleEndian: return QStringLiteral("int16 LE");
    case StorageKind::UInt16BigEndian: return QStringLiteral("uint16 BE");
    case StorageKind::Int16BigEndian: return QStringLiteral("int16 BE");
    case StorageKind::UInt16Separated: return QStringLiteral("uint16, раздельные плоскости");
    case StorageKind::Unknown: break;
    }
    return QStringLiteral("неизвестный тип");
}

qint64 storageMinimum(openj7::StorageKind storage, int width)
{
    const bool signedValue = storage == openj7::StorageKind::Int8
        || storage == openj7::StorageKind::Int16LittleEndian
        || storage == openj7::StorageKind::Int16BigEndian;
    if (!signedValue)
        return 0;
    return width == 1 ? -128 : -32768;
}

qint64 storageMaximum(openj7::StorageKind storage, int width)
{
    const bool signedValue = storage == openj7::StorageKind::Int8
        || storage == openj7::StorageKind::Int16LittleEndian
        || storage == openj7::StorageKind::Int16BigEndian;
    if (signedValue)
        return width == 1 ? 127 : 32767;
    return width == 1 ? 255 : 65535;
}

QPair<double, double> calibrationDisplayRange(const openj7::Calibration &calibration)
{
    const qint64 minimum = storageMinimum(calibration.storage, calibration.elementWidth);
    const qint64 maximum = storageMaximum(calibration.storage, calibration.elementWidth);
    QVector<double> candidates{static_cast<double>(minimum), static_cast<double>(maximum)};
    if (calibration.hasUsableValueConversion()) {
        candidates.clear();
        const qint64 nearZeroCandidates[] = {minimum, maximum, 0, -1, 1};
        for (const qint64 raw : nearZeroCandidates) {
            if (raw < minimum || raw > maximum)
                continue;
            double physical = 0.0;
            if (calibration.rawToPhysical(raw, &physical))
                candidates.append(physical);
        }
    }
    if (candidates.isEmpty())
        return {static_cast<double>(minimum), static_cast<double>(maximum)};
    const auto bounds = std::minmax_element(candidates.cbegin(), candidates.cend());
    return {*bounds.first, *bounds.second};
}

double calibrationDisplayValue(const openj7::Calibration &calibration, qint64 raw)
{
    double physical = static_cast<double>(raw);
    return calibration.rawToPhysical(raw, &physical) ? physical : static_cast<double>(raw);
}

bool calibrationRawValue(const openj7::Calibration &calibration, double displayed,
                          qint64 *raw, QString *error = nullptr)
{
    if (!raw || !std::isfinite(displayed)) {
        if (error)
            *error = QStringLiteral("Введите конечное числовое значение.");
        return false;
    }
    double rawValue = displayed;
    if (calibration.hasUsableValueConversion()
        && !calibration.physicalToRaw(displayed, &rawValue)) {
        if (error)
            *error = QStringLiteral("Значение нельзя перевести в формат BIN.");
        return false;
    }
    const double rounded = std::round(rawValue);
    const qint64 minimum = storageMinimum(calibration.storage, calibration.elementWidth);
    const qint64 maximum = storageMaximum(calibration.storage, calibration.elementWidth);
    if (!std::isfinite(rounded) || rounded < static_cast<double>(minimum)
        || rounded > static_cast<double>(maximum)) {
        if (error)
            *error = QStringLiteral("Значение выходит за диапазон хранения BIN (%1…%2).")
                .arg(minimum).arg(maximum);
        return false;
    }
    *raw = static_cast<qint64>(rounded);
    return true;
}

bool parseDisplayNumber(const QString &text, double *value)
{
    if (!value)
        return false;
    bool ok = false;
    *value = QLocale::system().toDouble(text.trimmed(), &ok);
    if (!ok)
        *value = QLocale::c().toDouble(text.trimmed(), &ok);
    return ok && std::isfinite(*value);
}

QColor calibrationColor(double value, double minimum, double maximum)
{
    const double span = qMax(1e-12, maximum - minimum);
    const double normalized = qBound(0.0, (value - minimum) / span, 1.0);
    return QColor::fromHsv(qBound(0, 245 - qRound(normalized * 245.0), 245), 145, 245);
}

QString axisCellText(const QVector<double> &coordinates, int index, int count)
{
    if (coordinates.size() == count && index >= 0 && index < coordinates.size()
        && std::isfinite(coordinates.at(index)))
        return QString::number(coordinates.at(index), 'g', 6);
    return QString::number(index);
}

bool resolvedIdentityAddress(const openj7::IdentificationField &field, quint32 *address)
{
    if (!field.relativeAddress && field.address != 0 && field.address != 0xFFFFFFFFu) {
        *address = field.address;
        return true;
    }

    // Отрицательные адреса CTM — идентификаторы полей структуры 0xBE52.
    if (field.relativeAddress) {
        if (openj7::binaryImageAddress(field.address) != field.address) {
            *address = openj7::binaryImageAddress(field.address);
            return true;
        }
        switch (static_cast<quint16>(field.address)) {
        case 0xFF9Cu: *address = 0xBE5Eu; return true;
        case 0xFF9Bu: *address = 0xBE97u; return true;
        case 0xFF9Au: *address = 0xBEBEu; return true;
        case 0xFF99u: *address = 0xBEADu; return true;
        case 0xFF98u: *address = 0xBE86u; return true;
        case 0xFF97u: *address = 0xBE75u; return true;
        default: break;
        }
    }
    return false;
}

QString calibrationShapeType(const openj7::Calibration &calibration)
{
    using openj7::CalibrationRecordKind;
    if (calibration.recordKind == CalibrationRecordKind::Flags)
        return QStringLiteral("страница флагов");
    if (calibration.recordKind == CalibrationRecordKind::Identification)
        return QStringLiteral("идентификационные данные");
    if (calibration.recordKind != CalibrationRecordKind::Numeric)
        return QStringLiteral("неподдерживаемый тип");
    if (calibration.rows == 1 && calibration.columns == 1)
        return QStringLiteral("скаляр");
    if (calibration.rows == 1 || calibration.columns == 1)
        return QStringLiteral("2D-график");
    return QStringLiteral("3D-карта");
}

int calibrationId(const openj7::Calibration &calibration)
{
    if (calibration.j7RecordIndex >= 0)
        return calibration.j7RecordIndex;

    const QRegularExpression expression(
        QStringLiteral("(?:^|_)CAL_(\\d+)_"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = expression.match(calibration.identifier);
    return match.hasMatch() ? match.captured(1).toInt() : -1;
}

void mergeAxisMetadata(openj7::Calibration &target,
                       const openj7::Calibration &metadata)
{
    if (!metadata.xAxisUnit.isEmpty())
        target.xAxisUnit = metadata.xAxisUnit;
    if (!metadata.yAxisUnit.isEmpty())
        target.yAxisUnit = metadata.yAxisUnit;
    if (metadata.xAxisValues.size() == target.columns)
        target.xAxisValues = metadata.xAxisValues;
    if (metadata.yAxisValues.size() == target.rows)
        target.yAxisValues = metadata.yAxisValues;
    if (!metadata.xAxisReference.isEmpty())
        target.xAxisReference = metadata.xAxisReference;
    if (!metadata.yAxisReference.isEmpty())
        target.yAxisReference = metadata.yAxisReference;
    if (metadata.valueConversionKnown || !target.valueConversionKnown) {
        if (!metadata.valueUnit.isEmpty())
            target.valueUnit = metadata.valueUnit;
        target.valueScale = metadata.valueScale;
        target.valueOffset = metadata.valueOffset;
        target.valueConversionKnown = metadata.valueConversionKnown;
        target.valueConversionReciprocal = metadata.valueConversionReciprocal;
        target.valueConversionNumerator = metadata.valueConversionNumerator;
        target.valueConversionDenominator = metadata.valueConversionDenominator;
    }
}

}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    undoStack_.setUndoLimit(0);
    setWindowTitle(QStringLiteral("OpenJ7 Studio"));
    setWindowIcon(QIcon(QStringLiteral(":/openj7/studio-icon.png")));
    resize(1120, 720);

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);
    mainSplitter_ = new QSplitter(Qt::Horizontal, central);
    primarySplitter_ = new QSplitter(Qt::Horizontal, mainSplitter_);
    mainSplitter_->addWidget(primarySplitter_);
    tree_ = new QTreeWidget(primarySplitter_);
    primarySplitter_->addWidget(tree_);
    tree_->setHeaderLabel(QStringLiteral("Калибровки"));
    tree_->setMinimumWidth(280);

    auto *right = new QWidget(primarySplitter_);
    primarySplitter_->addWidget(right);
    auto *rightLayout = new QVBoxLayout(right);
    details_ = new QLabel(QStringLiteral("Откройте BIN и карту A2L или .j7."), right);
    details_->setWordWrap(true);
    viewStack_ = new QStackedWidget(right);

    tablePage_ = new QWidget(viewStack_);
    auto *tableLayout = new QVBoxLayout(tablePage_);
    tableLayout->setContentsMargins(0, 0, 0, 0);
    mapViewBar_ = new QWidget(tablePage_);
    auto *mapViewBar = mapViewBar_;
    auto *mapViewLayout = new QHBoxLayout(mapViewBar);
    mapViewLayout->setContentsMargins(0, 0, 0, 0);
    plotViewButton_ = new QPushButton(QStringLiteral("Поверхность"), mapViewBar);
    plotViewButton_->setCheckable(true);
    tableViewButton_ = new QPushButton(QStringLiteral("Таблица"), mapViewBar);
    tableViewButton_->setCheckable(true);
    mapViewGroup_ = new QButtonGroup(mapViewBar);
    mapViewGroup_->setExclusive(true);
    mapViewGroup_->addButton(plotViewButton_);
    mapViewGroup_->addButton(tableViewButton_);
    mapViewLayout->addWidget(plotViewButton_);
    mapViewLayout->addWidget(tableViewButton_);
    mapViewLayout->addStretch(1);
    tableLayout->addWidget(mapViewBar);
    mapViewBar_->hide();
    details_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    plot_ = new CalibrationPlotWidget(tablePage_);
    plot_->hide();
    plotControls_ = new QWidget(tablePage_);
    auto *plotControlsLayout = new QHBoxLayout(plotControls_);
    plotControlsLayout->setContentsMargins(8, 0, 8, 0);
    sliceLabel_ = new QLabel(QStringLiteral("Срез: 0"), plotControls_);
    sliceSlider_ = new QSlider(Qt::Horizontal, plotControls_);
    sliceSlider_->setRange(0, 0);
    sliceSlider_->setMinimumWidth(180);
    plot3dCheck_ = new QCheckBox(QStringLiteral("3D"), plotControls_);
    plot3dCheck_->setChecked(true);
    plotControlsLayout->addWidget(sliceLabel_);
    plotControlsLayout->addWidget(sliceSlider_, 1);
    plotControlsLayout->addWidget(plot3dCheck_);
    plotControls_->hide();

    table_ = new QTableWidget(tablePage_);
    table_->setEditTriggers(QAbstractItemView::DoubleClicked
                            | QAbstractItemView::EditKeyPressed
                            | QAbstractItemView::SelectedClicked);
    table_->setSelectionBehavior(QAbstractItemView::SelectItems);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setAlternatingRowColors(true);
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    table_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    tableLayout->addWidget(plot_, 1);
    tableLayout->addWidget(plotControls_);
    tableLayout->addWidget(table_, 1);
    table_->hide();

    mapEditBar_ = new QWidget(tablePage_);
    auto *mapEditLayout = new QHBoxLayout(mapEditBar_);
    mapEditLayout->setContentsMargins(0, 3, 0, 0);
    mapEditLayout->setSpacing(6);

    auto *setGroup = new QGroupBox(QStringLiteral("Установить в"), mapEditBar_);
    auto *setLayout = new QHBoxLayout(setGroup);
    setLayout->setContentsMargins(6, 5, 6, 5);
    setValueSpin_ = new QDoubleSpinBox(setGroup);
    setValueSpin_->setDecimals(8);
    setValueSpin_->setRange(-1000000000.0, 1000000000.0);
    setValueSpin_->setSingleStep(0.1);
    setValueSpin_->setMinimumWidth(76);
    setValueButton_ = new QPushButton(QStringLiteral("→"), setGroup);
    setValueButton_->setToolTip(QStringLiteral("Установить значение выбранным точкам"));
    setLayout->addWidget(setValueSpin_);
    setLayout->addWidget(setValueButton_);
    mapEditLayout->addWidget(setGroup);

    auto *changeGroup = new QGroupBox(QStringLiteral("Изменить на"), mapEditBar_);
    auto *changeLayout = new QHBoxLayout(changeGroup);
    changeLayout->setContentsMargins(6, 5, 6, 5);
    changeAmountSpin_ = new QDoubleSpinBox(changeGroup);
    changeAmountSpin_->setRange(-1000000.0, 1000000.0);
    changeAmountSpin_->setDecimals(2);
    changeAmountSpin_->setMinimumWidth(76);
    changePercentCheck_ = new QCheckBox(QStringLiteral("%"), changeGroup);
    changeValueButton_ = new QPushButton(QStringLiteral("→"), changeGroup);
    changeValueButton_->setToolTip(QStringLiteral(
        "Прибавить число или изменить выбранные значения на указанный процент"));
    changeLayout->addWidget(changeAmountSpin_);
    changeLayout->addWidget(changePercentCheck_);
    changeLayout->addWidget(changeValueButton_);
    mapEditLayout->addWidget(changeGroup);

    auto *interpolationGroup = new QGroupBox(QStringLiteral("Интерполяция"), mapEditBar_);
    auto *interpolationLayout = new QHBoxLayout(interpolationGroup);
    interpolationLayout->setContentsMargins(6, 5, 6, 5);
    auto *interpolationPreview = new InterpolationPreviewWidget(interpolationGroup);
    interpolationLayout->addWidget(interpolationPreview);
    auto *coefficientLayout = new QGridLayout;
    coefficientLayout->setContentsMargins(0, 0, 0, 0);
    risingInterpolationLabel_ = new QLabel(QStringLiteral("Рост 100%"), interpolationGroup);
    fallingInterpolationLabel_ = new QLabel(QStringLiteral("Спад 100%"), interpolationGroup);
    risingInterpolationSlider_ = new QSlider(Qt::Horizontal, interpolationGroup);
    fallingInterpolationSlider_ = new QSlider(Qt::Horizontal, interpolationGroup);
    for (QSlider *slider : {risingInterpolationSlider_, fallingInterpolationSlider_}) {
        slider->setRange(25, 400);
        slider->setValue(100);
        slider->setPageStep(25);
        slider->setMinimumWidth(90);
    }
    auto *showInterpolationPoints = new QCheckBox(QStringLiteral("Точки"), interpolationGroup);
    interpolateButton_ = new QPushButton(QStringLiteral("Применить"), interpolationGroup);
    interpolateButton_->setToolTip(QStringLiteral(
        "Заполнить значениями промежуток между крайними выделенными точками одной линии"));
    coefficientLayout->addWidget(risingInterpolationLabel_, 0, 0);
    coefficientLayout->addWidget(risingInterpolationSlider_, 0, 1);
    coefficientLayout->addWidget(fallingInterpolationLabel_, 1, 0);
    coefficientLayout->addWidget(fallingInterpolationSlider_, 1, 1);
    coefficientLayout->addWidget(showInterpolationPoints, 2, 0);
    coefficientLayout->addWidget(interpolateButton_, 2, 1);
    interpolationLayout->addLayout(coefficientLayout, 1);
    mapEditLayout->addWidget(interpolationGroup, 1);

    selectionInfo_ = new QLabel(QStringLiteral("Выбрано: 0"), mapEditBar_);
    selectionInfo_->setMinimumWidth(82);
    mapEditLayout->addWidget(selectionInfo_);
    mapEditScrollArea_ = new QScrollArea(tablePage_);
    mapEditScrollArea_->setWidget(mapEditBar_);
    mapEditScrollArea_->setWidgetResizable(false);
    mapEditScrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    mapEditScrollArea_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    mapEditScrollArea_->setFrameShape(QFrame::NoFrame);
    mapEditScrollArea_->setMinimumWidth(0);
    mapEditScrollArea_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    mapEditScrollArea_->setFixedHeight(mapEditBar_->sizeHint().height());
    tableLayout->addWidget(mapEditScrollArea_);
    mapEditScrollArea_->hide();
    mapEditBar_->hide();

    scalarPage_ = new QWidget(viewStack_);
    auto *scalarLayout = new QVBoxLayout(scalarPage_);
    scalarLayout->setContentsMargins(18, 12, 18, 18);
    auto *scalarHeading = new QLabel(QStringLiteral("Значение калибровки"), scalarPage_);
    scalarHeading->setAlignment(Qt::AlignCenter);
    scalarHeading->setStyleSheet(QStringLiteral("font-weight: bold;"));
    scalarLayout->addWidget(scalarHeading);
    auto *scalarSeparator = new QFrame(scalarPage_);
    scalarSeparator->setFrameShape(QFrame::HLine);
    scalarSeparator->setFrameShadow(QFrame::Sunken);
    scalarLayout->addWidget(scalarSeparator);
    scalarLayout->addStretch(1);
    auto *scalarPanel = new QWidget(scalarPage_);
    scalarPanel->setMaximumWidth(500);
    auto *scalarPanelLayout = new QGridLayout(scalarPanel);
    scalarPanelLayout->setContentsMargins(12, 6, 12, 6);
    scalarPanelLayout->setHorizontalSpacing(18);
    scalarPanelLayout->setVerticalSpacing(12);
    scalarCurrent_ = new QSpinBox(scalarPage_);
    scalarCurrent_->setRange(0, 65535);
    scalarCurrent_->setMinimumWidth(150);
    scalarPrevious_ = new QLabel(QStringLiteral("—"), scalarPanel);
    scalarMinimum_ = new QLabel(QStringLiteral("—"), scalarPanel);
    scalarMaximum_ = new QLabel(QStringLiteral("—"), scalarPanel);
    auto *interactiveProgress = new InteractiveProgressBar(scalarPanel);
    scalarProgress_ = interactiveProgress;
    interactiveProgress->setInteractionHandlers(
        [this] { beginScalarScrub(); },
        [this](int value) { updateScalarScrub(value); },
        [this] { finishScalarScrub(); });
    scalarProgress_->setOrientation(Qt::Vertical);
    scalarProgress_->setTextVisible(false);
    scalarProgress_->setFixedSize(26, 124);
    scalarPanelLayout->addWidget(new QLabel(QStringLiteral("Максимальное значение"), scalarPanel), 0, 0);
    scalarPanelLayout->addWidget(scalarMaximum_, 0, 1);
    scalarPanelLayout->addWidget(new QLabel(QStringLiteral("Текущее значение"), scalarPanel), 1, 0);
    scalarPanelLayout->addWidget(scalarCurrent_, 1, 1);
    scalarPanelLayout->addWidget(new QLabel(QStringLiteral("Прошлое значение"), scalarPanel), 2, 0);
    scalarPanelLayout->addWidget(scalarPrevious_, 2, 1);
    scalarPanelLayout->addWidget(new QLabel(QStringLiteral("Минимальное значение"), scalarPanel), 3, 0);
    scalarPanelLayout->addWidget(scalarMinimum_, 3, 1);
    scalarPanelLayout->addWidget(scalarProgress_, 0, 2, 4, 1, Qt::AlignCenter);
    scalarPanelLayout->setColumnStretch(1, 1);
    scalarLayout->addWidget(scalarPanel, 0, Qt::AlignHCenter);
    scalarLayout->addStretch(2);

    flagsTable_ = new QTableWidget(viewStack_);
    flagsTable_->setColumnCount(1);
    flagsTable_->horizontalHeader()->hide();
    flagsTable_->verticalHeader()->hide();
    flagsTable_->setShowGrid(false);
    flagsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    flagsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    flagsTable_->setSelectionMode(QAbstractItemView::NoSelection);
    flagsTable_->verticalHeader()->setDefaultSectionSize(28);

    identificationTable_ = new QTableWidget(viewStack_);
    identificationTable_->setColumnCount(2);
    identificationTable_->horizontalHeader()->hide();
    identificationTable_->verticalHeader()->hide();
    identificationTable_->setShowGrid(false);
    identificationTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
    identificationTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Interactive);
    identificationTable_->setColumnWidth(0, 360);
    identificationTable_->setColumnWidth(1, 250);
    identificationTable_->verticalHeader()->setDefaultSectionSize(32);
    identificationTable_->setSelectionMode(QAbstractItemView::NoSelection);
    identificationTable_->setEditTriggers(QAbstractItemView::DoubleClicked
                                           | QAbstractItemView::EditKeyPressed
                                           | QAbstractItemView::SelectedClicked);

    unusedCalibrationPage_ = new QWidget(viewStack_);
    auto *unusedLayout = new QVBoxLayout(unusedCalibrationPage_);
    unusedLayout->addStretch(1);
    auto *unusedWarning = new QLabel(
        QStringLiteral("Калибровка не используется в данном ПО"), unusedCalibrationPage_);
    unusedWarning->setAlignment(Qt::AlignCenter);
    unusedWarning->setWordWrap(true);
    unusedLayout->addWidget(unusedWarning);
    editUnusedCalibrationButton_ = new QPushButton(
        QStringLiteral("Редактировать всё равно"), unusedCalibrationPage_);
    unusedLayout->addWidget(editUnusedCalibrationButton_, 0, Qt::AlignHCenter);
    unusedLayout->addStretch(1);
    connect(editUnusedCalibrationButton_, &QPushButton::clicked, this, [this] {
        if (activeCalibrationIndex_ < 0 || activeCalibrationIndex_ >= visibleCalibrations_.size())
            return;
        const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
        editAnywayCalibrationAddresses_.insert(
            calibration.binarySegmentOffset
                + openj7::binaryImageAddress(calibration.targetAddress));
        showCalibration(tree_->currentItem());
    });

    viewStack_->addWidget(tablePage_);
    viewStack_->addWidget(scalarPage_);
    viewStack_->addWidget(flagsTable_);
    viewStack_->addWidget(identificationTable_);
    viewStack_->addWidget(unusedCalibrationPage_);
    rightLayout->addWidget(details_);
    rightLayout->addWidget(viewStack_, 1);

    comparisonSplitter_ = new QSplitter(Qt::Horizontal, mainSplitter_);
    mainSplitter_->addWidget(comparisonSplitter_);
    comparisonPanel_ = new QWidget(comparisonSplitter_);
    comparisonSplitter_->addWidget(comparisonPanel_);
    auto *comparisonLayout = new QVBoxLayout(comparisonPanel_);
    comparisonLayout->setContentsMargins(6, 6, 6, 6);
    comparisonDetails_ = new QLabel(
        QStringLiteral("Выберите калибровку сравниваемой прошивки."), comparisonPanel_);
    comparisonDetails_->setWordWrap(true);
    comparisonLayout->addWidget(comparisonDetails_);
    comparisonViewStack_ = new QStackedWidget(comparisonPanel_);
    comparisonMapPage_ = new QWidget(comparisonViewStack_);
    auto *comparisonMapLayout = new QVBoxLayout(comparisonMapPage_);
    comparisonMapLayout->setContentsMargins(0, 0, 0, 0);
    comparisonMapViewBar_ = new QWidget(comparisonMapPage_);
    auto *comparisonMapViewLayout = new QHBoxLayout(comparisonMapViewBar_);
    comparisonMapViewLayout->setContentsMargins(0, 0, 0, 0);
    comparisonPlotViewButton_ = new QPushButton(QStringLiteral("График"),
                                                 comparisonMapViewBar_);
    comparisonPlotViewButton_->setCheckable(true);
    comparisonTableViewButton_ = new QPushButton(QStringLiteral("Таблица"),
                                                  comparisonMapViewBar_);
    comparisonTableViewButton_->setCheckable(true);
    auto *comparisonMapViewGroup = new QButtonGroup(comparisonMapViewBar_);
    comparisonMapViewGroup->setExclusive(true);
    comparisonMapViewGroup->addButton(comparisonPlotViewButton_);
    comparisonMapViewGroup->addButton(comparisonTableViewButton_);
    comparisonMapViewLayout->addWidget(comparisonPlotViewButton_);
    comparisonMapViewLayout->addWidget(comparisonTableViewButton_);
    comparisonMapViewLayout->addStretch(1);
    comparisonMapLayout->addWidget(comparisonMapViewBar_);

    comparisonPlot_ = new CalibrationPlotWidget(comparisonMapPage_);
    comparisonPlotControls_ = new QWidget(comparisonMapPage_);
    auto *comparisonPlotControlsLayout = new QHBoxLayout(comparisonPlotControls_);
    comparisonPlotControlsLayout->setContentsMargins(8, 0, 8, 0);
    comparisonSliceLabel_ = new QLabel(QStringLiteral("Срез: 0"),
                                        comparisonPlotControls_);
    comparisonSliceSlider_ = new QSlider(Qt::Horizontal, comparisonPlotControls_);
    comparisonSliceSlider_->setRange(0, 0);
    comparisonSliceSlider_->setMinimumWidth(120);
    comparisonPlot3dCheck_ = new QCheckBox(QStringLiteral("3D"),
                                            comparisonPlotControls_);
    comparisonPlot3dCheck_->setChecked(true);
    comparisonPlotControlsLayout->addWidget(comparisonSliceLabel_);
    comparisonPlotControlsLayout->addWidget(comparisonSliceSlider_, 1);
    comparisonPlotControlsLayout->addWidget(comparisonPlot3dCheck_);
    comparisonMapLayout->addWidget(comparisonPlot_, 1);
    comparisonMapLayout->addWidget(comparisonPlotControls_);

    comparisonTable_ = new QTableWidget(comparisonMapPage_);
    comparisonTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    comparisonTable_->setSelectionMode(QAbstractItemView::NoSelection);
    comparisonTable_->setAlternatingRowColors(true);
    comparisonTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    comparisonTable_->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    comparisonMapLayout->addWidget(comparisonTable_, 1);
    comparisonTable_->hide();
    comparisonPlotControls_->hide();

    comparisonScalarPage_ = new QWidget(comparisonViewStack_);
    auto *comparisonScalarLayout = new QVBoxLayout(comparisonScalarPage_);
    comparisonScalarLayout->setContentsMargins(18, 12, 18, 18);
    auto *comparisonScalarHeading = new QLabel(QStringLiteral("Значение калибровки"),
                                                comparisonScalarPage_);
    comparisonScalarHeading->setAlignment(Qt::AlignCenter);
    comparisonScalarHeading->setStyleSheet(QStringLiteral("font-weight: bold;"));
    comparisonScalarLayout->addWidget(comparisonScalarHeading);
    auto *comparisonScalarSeparator = new QFrame(comparisonScalarPage_);
    comparisonScalarSeparator->setFrameShape(QFrame::HLine);
    comparisonScalarSeparator->setFrameShadow(QFrame::Sunken);
    comparisonScalarLayout->addWidget(comparisonScalarSeparator);
    comparisonScalarLayout->addStretch(1);
    auto *comparisonScalarPanel = new QWidget(comparisonScalarPage_);
    comparisonScalarPanel->setMaximumWidth(500);
    auto *comparisonScalarPanelLayout = new QGridLayout(comparisonScalarPanel);
    comparisonScalarPanelLayout->setContentsMargins(12, 6, 12, 6);
    comparisonScalarPanelLayout->setHorizontalSpacing(18);
    comparisonScalarPanelLayout->setVerticalSpacing(12);
    comparisonScalarMaximum_ = new QLabel(QStringLiteral("—"), comparisonScalarPanel);
    comparisonScalarCurrent_ = new QLabel(QStringLiteral("—"), comparisonScalarPanel);
    comparisonScalarPrevious_ = new QLabel(QStringLiteral("—"), comparisonScalarPanel);
    comparisonScalarMinimum_ = new QLabel(QStringLiteral("—"), comparisonScalarPanel);
    comparisonScalarProgress_ = new QProgressBar(comparisonScalarPanel);
    comparisonScalarProgress_->setOrientation(Qt::Vertical);
    comparisonScalarProgress_->setTextVisible(false);
    comparisonScalarProgress_->setFixedSize(26, 124);
    comparisonScalarPanelLayout->addWidget(
        new QLabel(QStringLiteral("Максимальное значение"), comparisonScalarPanel), 0, 0);
    comparisonScalarPanelLayout->addWidget(comparisonScalarMaximum_, 0, 1);
    comparisonScalarPanelLayout->addWidget(
        new QLabel(QStringLiteral("Текущее значение"), comparisonScalarPanel), 1, 0);
    comparisonScalarPanelLayout->addWidget(comparisonScalarCurrent_, 1, 1);
    comparisonScalarPanelLayout->addWidget(
        new QLabel(QStringLiteral("Прошлое значение"), comparisonScalarPanel), 2, 0);
    comparisonScalarPanelLayout->addWidget(comparisonScalarPrevious_, 2, 1);
    comparisonScalarPanelLayout->addWidget(
        new QLabel(QStringLiteral("Минимальное значение"), comparisonScalarPanel), 3, 0);
    comparisonScalarPanelLayout->addWidget(comparisonScalarMinimum_, 3, 1);
    comparisonScalarPanelLayout->addWidget(comparisonScalarProgress_, 0, 2, 4, 1,
                                            Qt::AlignCenter);
    comparisonScalarPanelLayout->setColumnStretch(1, 1);
    comparisonScalarLayout->addWidget(comparisonScalarPanel, 0, Qt::AlignHCenter);
    comparisonScalarLayout->addStretch(2);

    comparisonFlagsTable_ = new QTableWidget(comparisonViewStack_);
    comparisonFlagsTable_->setColumnCount(1);
    comparisonFlagsTable_->horizontalHeader()->hide();
    comparisonFlagsTable_->verticalHeader()->hide();
    comparisonFlagsTable_->setShowGrid(false);
    comparisonFlagsTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    comparisonFlagsTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    comparisonFlagsTable_->setSelectionMode(QAbstractItemView::NoSelection);
    comparisonFlagsTable_->verticalHeader()->setDefaultSectionSize(28);

    comparisonIdentificationTable_ = new QTableWidget(comparisonViewStack_);
    comparisonIdentificationTable_->setColumnCount(2);
    comparisonIdentificationTable_->horizontalHeader()->hide();
    comparisonIdentificationTable_->verticalHeader()->hide();
    comparisonIdentificationTable_->setShowGrid(false);
    comparisonIdentificationTable_->setAlternatingRowColors(true);
    comparisonIdentificationTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    comparisonIdentificationTable_->setSelectionMode(QAbstractItemView::NoSelection);
    comparisonIdentificationTable_->horizontalHeader()->setSectionResizeMode(
        0, QHeaderView::ResizeToContents);
    comparisonIdentificationTable_->horizontalHeader()->setSectionResizeMode(
        1, QHeaderView::Stretch);

    comparisonViewStack_->addWidget(comparisonMapPage_);
    comparisonViewStack_->addWidget(comparisonScalarPage_);
    comparisonViewStack_->addWidget(comparisonFlagsTable_);
    comparisonViewStack_->addWidget(comparisonIdentificationTable_);
    comparisonLayout->addWidget(comparisonViewStack_, 1);
    comparisonTree_ = new QTreeWidget(comparisonSplitter_);
    comparisonSplitter_->addWidget(comparisonTree_);
    comparisonTree_->setHeaderLabel(QStringLiteral("Калибровки сравниваемой прошивки"));
    comparisonTree_->setMinimumWidth(280);
    primarySplitter_->setStretchFactor(1, 1);
    comparisonSplitter_->setStretchFactor(0, 1);
    comparisonPanel_->hide();
    comparisonTree_->hide();
    comparisonSplitter_->hide();
    mainSplitter_->setStretchFactor(0, 1);
    mainSplitter_->setStretchFactor(1, 1);
    layout->addWidget(mainSplitter_);
    setCentralWidget(central);

    auto *baseLabel = new QLabel(QStringLiteral("Базовый адрес BIN:"), this);
    binaryBase_ = new QSpinBox(this);
    binaryBase_->setRange(0, 0xFFFF);
    binaryBase_->setDisplayIntegerBase(16);
    binaryBase_->setPrefix(QStringLiteral("0x"));
    binaryBase_->setToolTip(QStringLiteral(
        "Адрес, соответствующий первому байту файла BIN. Для полного образа C509 обычно 0x0000."));
    auto *baseWidget = new QWidget(this);
    auto *baseLayout = new QHBoxLayout(baseWidget);
    baseLayout->setContentsMargins(0, 0, 0, 0);
    baseLayout->addWidget(baseLabel);
    baseLayout->addWidget(binaryBase_);
    statusBar()->addPermanentWidget(baseWidget);

    createActions();
    connect(tree_, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current) { showCalibration(current); });
    connect(comparisonTree_, &QTreeWidget::currentItemChanged, this,
            [this](QTreeWidgetItem *current) { showComparisonCalibration(current); });
    connect(table_, &QTableWidget::itemChanged, this,
            [this](QTableWidgetItem *item) { onCellChanged(item); });
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this,
            [this] { syncTableSelectionToPlot(); });
    connect(flagsTable_, &QTableWidget::itemChanged, this,
            [this](QTableWidgetItem *item) { onFlagCellChanged(item); });
    connect(plotViewButton_, &QPushButton::clicked, this,
            [this] { setMapView(true); });
    connect(tableViewButton_, &QPushButton::clicked, this,
            [this] { setMapView(false); });
    connect(comparisonPlotViewButton_, &QPushButton::clicked, this,
            [this] { setMapView(true); });
    connect(comparisonTableViewButton_, &QPushButton::clicked, this,
            [this] { setMapView(false); });
    connect(plot3dCheck_, &QCheckBox::toggled, plot_,
            [this](bool enabled) { plot_->setThreeDimensional(enabled); });
    connect(plot3dCheck_, &QCheckBox::toggled, comparisonPlot3dCheck_,
            [this](bool enabled) {
                const QSignalBlocker blocker(comparisonPlot3dCheck_);
                comparisonPlot3dCheck_->setChecked(enabled);
                comparisonPlot_->setThreeDimensional(enabled);
            });
    connect(comparisonPlot3dCheck_, &QCheckBox::toggled, plot3dCheck_,
            [this](bool enabled) {
                const QSignalBlocker blocker(plot3dCheck_);
                plot3dCheck_->setChecked(enabled);
                comparisonPlot_->setThreeDimensional(enabled);
                plot_->setThreeDimensional(enabled);
            });
    connect(sliceSlider_, &QSlider::valueChanged, this, [this](int row) {
        sliceLabel_->setText(QStringLiteral("Срез: %1").arg(row));
        plot_->setSliceIndex(row);
        const int comparisonRow = qBound(comparisonSliceSlider_->minimum(), row,
                                         comparisonSliceSlider_->maximum());
        {
            const QSignalBlocker blocker(comparisonSliceSlider_);
            comparisonSliceSlider_->setValue(comparisonRow);
        }
        comparisonSliceLabel_->setText(QStringLiteral("Срез: %1").arg(comparisonRow));
        comparisonPlot_->setSliceIndex(comparisonRow);
    });
    connect(comparisonSliceSlider_, &QSlider::valueChanged, this, [this](int row) {
        comparisonSliceLabel_->setText(QStringLiteral("Срез: %1").arg(row));
        comparisonPlot_->setSliceIndex(row);
        const int mainRow = qBound(sliceSlider_->minimum(), row, sliceSlider_->maximum());
        {
            const QSignalBlocker blocker(sliceSlider_);
            sliceSlider_->setValue(mainRow);
        }
        sliceLabel_->setText(QStringLiteral("Срез: %1").arg(mainRow));
        plot_->setSliceIndex(mainRow);
    });
    plot_->setSelectionChanged([this](QVector<int> indices) {
        syncPlotSelectionToTable(std::move(indices));
    });
    plot_->setPointDoubleClicked([this](int index, double oldValue) {
        editPlotPoint(index, oldValue);
    });
    connect(setValueButton_, &QPushButton::clicked, this,
            [this] { applyValueToSelection(); });
    connect(changeValueButton_, &QPushButton::clicked, this,
            [this] { changeSelectionValues(); });
    connect(interpolateButton_, &QPushButton::clicked, this,
            [this] { interpolateSelection(); });
    const auto updateInterpolationPreview = [this, interpolationPreview,
                                              showInterpolationPoints] {
        risingInterpolationLabel_->setText(
            QStringLiteral("Рост %1%").arg(risingInterpolationSlider_->value()));
        fallingInterpolationLabel_->setText(
            QStringLiteral("Спад %1%").arg(fallingInterpolationSlider_->value()));
        interpolationPreview->setCoefficients(risingInterpolationSlider_->value(),
                                               fallingInterpolationSlider_->value());
        interpolationPreview->setShowPoints(showInterpolationPoints->isChecked());
    };
    connect(risingInterpolationSlider_, &QSlider::valueChanged, this,
            [updateInterpolationPreview] { updateInterpolationPreview(); });
    connect(fallingInterpolationSlider_, &QSlider::valueChanged, this,
            [updateInterpolationPreview] { updateInterpolationPreview(); });
    connect(showInterpolationPoints, &QCheckBox::toggled, this,
            [updateInterpolationPreview] { updateInterpolationPreview(); });
    updateInterpolationPreview();
    connect(scalarCurrent_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this](int value) { onScalarValueChanged(value); });
    connect(binaryBase_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this](int) { showCalibration(tree_->currentItem()); });
    updateStatus();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (maybeSave())
        event->accept();
    else
        event->ignore();
}

void MainWindow::createActions()
{
    auto makePlaceholderAction = [this](const QString &text, const QIcon &icon) {
        const QString markedText = text.startsWith(QLatin1Char('#'))
            ? text : QStringLiteral("#%1").arg(text);
        auto *action = new QAction(icon, markedText, this);
        action->setToolTip(markedText);
        action->setStatusTip(markedText);
        return action;
    };

    QMenu *fileMenu = menuBar()->addMenu(QStringLiteral("Файл"));
    QAction *openBinAction = fileMenu->addAction(QStringLiteral("Открыть"));
    openBinAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+O")));
    recentFilesMenu_ = fileMenu->addMenu(QStringLiteral("Открыть недавние"));
    connect(recentFilesMenu_, &QMenu::aboutToShow,
            this, &MainWindow::updateRecentFilesMenu);
    QMenu *loadMapMenu = fileMenu->addMenu(QStringLiteral("Открыть карту"));
    QAction *loadMapAction = loadMapMenu->addAction(QStringLiteral("Карту .j7…"));
    QAction *loadA2lAction = loadMapMenu->addAction(QStringLiteral("Карту A2L…"));
    QAction *saveAction = fileMenu->addAction(QStringLiteral("Сохранить"));
    saveAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+S")));
    QAction *saveAsAction = fileMenu->addAction(QStringLiteral("Сохранить как…"));
    saveAsAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+S")));
    fileMenu->addSeparator();
    QAction *printGraphAction = makePlaceholderAction(
        QStringLiteral("Печать графика"), QIcon());
    fileMenu->addAction(printGraphAction);
    fileMenu->addSeparator();
    QAction *exitAction = fileMenu->addAction(QStringLiteral("Выход"));
    exitAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+E")));
    updateRecentFilesMenu();

    QMenu *editMenu = menuBar()->addMenu(QStringLiteral("Правка"));
    QAction *undoAction = undoStack_.createUndoAction(this, QStringLiteral("Отменить"));
    undoAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Z")));
    undoAction->setShortcutContext(Qt::WindowShortcut);
    editMenu->addAction(undoAction);
    QAction *redoAction = undoStack_.createRedoAction(this, QStringLiteral("Повторить"));
    redoAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Y")));
    redoAction->setShortcutContext(Qt::WindowShortcut);
    editMenu->addAction(redoAction);
    editMenu->addSeparator();
    QAction *copyAction = new QAction(QStringLiteral("Копировать"), this);
    copyAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+C")));
    editMenu->addAction(copyAction);
    QAction *pasteAction = new QAction(QStringLiteral("Вставить"), this);
    pasteAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+V")));
    editMenu->addAction(pasteAction);
    editMenu->addSeparator();
    QAction *copyImageAction = new QAction(QStringLiteral("Копировать как рисунок"), this);
    copyImageAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+C")));
    editMenu->addAction(copyImageAction);
    QAction *hexEditorAction = makePlaceholderAction(
        QStringLiteral("HEX-редактор"), QIcon());
    hexEditorAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+H")));
    editMenu->addAction(hexEditorAction);

    auto *toolbar = addToolBar(QStringLiteral("Основная панель"));
    toolbar->setObjectName(QStringLiteral("mainToolbar"));
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    toolbar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    toolbar->setIconSize(QSize(22, 22));

    const auto iconFor = [this](QStyle::StandardPixmap icon) {
        QIcon iconImage = style()->standardIcon(icon);
        if (iconImage.isNull())
            iconImage = style()->standardIcon(QStyle::SP_FileIcon);
        return iconImage;
    };
    const auto addToolAction = [this, toolbar, &iconFor](
                                   QAction *command, const QString &text,
                                   QStyle::StandardPixmap icon) {
        command->setIcon(iconFor(icon));
        command->setToolTip(text);
        command->setStatusTip(text);
        toolbar->addAction(command);
    };
    const auto addToolStub = [&makePlaceholderAction, &iconFor, toolbar](
                                 const QString &text, QStyle::StandardPixmap icon) {
        toolbar->addAction(makePlaceholderAction(text, iconFor(icon)));
    };
    addToolAction(openBinAction, QStringLiteral("Открыть"), QStyle::SP_DirOpenIcon);
    addToolAction(saveAction, QStringLiteral("Сохранить"), QStyle::SP_DialogSaveButton);
    addToolAction(saveAsAction, QStringLiteral("Сохранить как"),
                  QStyle::SP_FileDialogDetailedView);
    QPixmap printPixmap(22, 22);
    printPixmap.fill(Qt::transparent);
    {
        QPainter painter(&printPixmap);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(QColor(65, 75, 88), 1.2));
        painter.setBrush(QColor(245, 247, 249));
        painter.drawRect(QRect(7, 2, 9, 6));
        painter.setBrush(QColor(190, 204, 218));
        painter.drawRoundedRect(QRect(3, 8, 16, 9), 2, 2);
        painter.setBrush(QColor(255, 255, 255));
        painter.drawRect(QRect(6, 13, 10, 7));
        painter.drawLine(8, 16, 14, 16);
        painter.drawLine(8, 18, 13, 18);
        painter.setBrush(QColor(72, 145, 202));
        painter.drawEllipse(QRect(15, 10, 2, 2));
    }
    toolbar->addAction(makePlaceholderAction(
        QStringLiteral("#Печать графика"), QIcon(printPixmap)));
    toolbar->addSeparator();
    addToolAction(copyAction, QStringLiteral("Копировать точки калибровки"),
                  QStyle::SP_FileDialogContentsView);
    addToolAction(pasteAction, QStringLiteral("Вставить точки калибровки"),
                  QStyle::SP_DialogApplyButton);
    addToolAction(undoAction, QStringLiteral("Отменить"), QStyle::SP_ArrowBack);
    addToolAction(redoAction, QStringLiteral("Повторить"), QStyle::SP_ArrowForward);
    toolbar->addSeparator();
    compareAction_ = new QAction(QStringLiteral("Сравнить прошивки"), this);
    compareAction_->setCheckable(true);
    compareAction_->setShortcut(QKeySequence(QStringLiteral("F2")));
    addToolAction(compareAction_, QStringLiteral("Сравнить прошивки"),
                  QStyle::SP_FileDialogDetailedView);
    resampleCalibrationAction_ = new QAction(
        QStringLiteral("Пересчитать калибровку по цепочке"), this);
    addToolAction(resampleCalibrationAction_,
                  QStringLiteral("Пересчитать калибровку по цепочке"),
                  QStyle::SP_BrowserReload);
    addToolStub(QStringLiteral("Информация о прошивке"), QStyle::SP_MessageBoxInformation);
    addToolStub(QStringLiteral("Поиск"), QStyle::SP_FileDialogContentsView);
    toolbar->addSeparator();
    addToolStub(QStringLiteral("Подключение"), QStyle::SP_DriveNetIcon);
    addToolStub(QStringLiteral("Помощь"), QStyle::SP_DialogHelpButton);

    QMenu *viewMenu = menuBar()->addMenu(QStringLiteral("Вид"));
    QAction *calibrationMenuAction = viewMenu->addAction(
        QStringLiteral("Меню калибровок"));
    calibrationMenuAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+F1")));
    calibrationMenuAction->setCheckable(true);
    calibrationMenuAction->setChecked(true);
    connect(calibrationMenuAction, &QAction::toggled, tree_, &QWidget::setVisible);
    QAction *toolbarMenuAction = toolbar->toggleViewAction();
    toolbarMenuAction->setText(QStringLiteral("Панель инструментов"));
    toolbarMenuAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+F2")));
    viewMenu->addAction(toolbarMenuAction);
    QAction *graphEditPanelAction = viewMenu->addAction(
        QStringLiteral("Панель редактирования графика"));
    graphEditPanelAction->setShortcut(QKeySequence(QStringLiteral("Ctrl+F3")));
    graphEditPanelAction->setCheckable(true);
    graphEditPanelAction->setChecked(false);
    connect(graphEditPanelAction, &QAction::toggled, mapEditScrollArea_, &QWidget::setVisible);
    QAction *hideAllAction = viewMenu->addAction(QStringLiteral("Скрыть все"));
    hideAllAction->setShortcut(QKeySequence(QStringLiteral("F5")));
    connect(hideAllAction, &QAction::triggered, this, [this, toolbar, calibrationMenuAction,
                                                        graphEditPanelAction] {
        tree_->hide();
        toolbar->hide();
        mapEditScrollArea_->hide();
        mapEditBar_->hide();
        plotControls_->hide();
        calibrationMenuAction->setChecked(false);
        graphEditPanelAction->setChecked(false);
    });

    QMenu *commandsMenu = menuBar()->addMenu(QStringLiteral("Команды"));
    commandsMenu->addAction(compareAction_);
    commandsMenu->addAction(makePlaceholderAction(
        QStringLiteral("Фиксировать контрольную сумму (Янв.5, VS5.1, Bosch M154)"), QIcon()));
    pasteFromFileAction_ = commandsMenu->addAction(
        QStringLiteral("Вставить калибровку из другого файла"));
    pasteFromFileAction_->setShortcut(QKeySequence(QStringLiteral("F3")));
    pasteFromComparedAction_ = commandsMenu->addAction(
        QStringLiteral("Вставить калибровку из сравниваемого"));
    pasteFromComparedAction_->setShortcut(QKeySequence(QStringLiteral("F4")));
    commandsMenu->addSeparator();
    exportCalibrationAction_ = commandsMenu->addAction(
        QStringLiteral("Экспорт калибровки в CTE…"));
    exportCalibrationAction_->setShortcut(QKeySequence(QStringLiteral("F6")));
    importCalibrationAction_ = commandsMenu->addAction(
        QStringLiteral("Импорт калибровки из CTE…"));
    importCalibrationAction_->setShortcut(QKeySequence(QStringLiteral("F7")));
    QAction *importCalibrationSetAction = makePlaceholderAction(
        QStringLiteral("Импортировать набор калибровок"), QIcon());
    importCalibrationSetAction->setShortcut(QKeySequence(QStringLiteral("F8")));
    commandsMenu->addAction(importCalibrationSetAction);
    commandsMenu->addSeparator();
    QAction *identifySoftwareAction = makePlaceholderAction(
        QStringLiteral("Определить версию ПО"), QIcon());
    identifySoftwareAction->setShortcut(QKeySequence(QStringLiteral("F9")));
    commandsMenu->addAction(identifySoftwareAction);
    QAction *editSoftwareDatabaseAction = makePlaceholderAction(
        QStringLiteral("Редактировать базу данных ПО"), QIcon());
    editSoftwareDatabaseAction->setShortcut(QKeySequence(QStringLiteral("F10")));
    commandsMenu->addAction(editSoftwareDatabaseAction);

    QMenu *toolsMenu = menuBar()->addMenu(QStringLiteral("Инструменты"));
    toolsMenu->addAction(makePlaceholderAction(
        QStringLiteral("Анализ нестандартной прошивки"), QIcon()));
    toolsMenu->addAction(makePlaceholderAction(QStringLiteral("Защита от копирования"), QIcon()));
    toolsMenu->addAction(makePlaceholderAction(
        QStringLiteral("Создать прошивку для записи EEPROM в Bosch M1.5.4"), QIcon()));
    toolsMenu->addSeparator();
    toolsMenu->addAction(resampleCalibrationAction_);
    toolsMenu->addSeparator();
    QAction *splitFileAction = toolsMenu->addAction(
        QStringLiteral("Разделить файл на 2 части"));
    QAction *mergeFilesAction = toolsMenu->addAction(QStringLiteral("Объединить файлы"));

    QMenu *configurationMenu = menuBar()->addMenu(QStringLiteral("Конфигурация"));
    configurationMenu->addAction(makePlaceholderAction(QStringLiteral("Настройка"), QIcon()));

    QMenu *helpMenu = menuBar()->addMenu(QStringLiteral("Помощь"));
    QAction *contentsAction = makePlaceholderAction(QStringLiteral("Содержание"), QIcon());
    contentsAction->setShortcut(QKeySequence(QStringLiteral("F1")));
    helpMenu->addAction(contentsAction);
    helpMenu->addAction(makePlaceholderAction(QStringLiteral("О программе…"), QIcon()));

    connect(copyAction, &QAction::triggered, this,
            [this] { copyCalibrationToClipboard(); });
    connect(pasteAction, &QAction::triggered, this,
            [this] { pasteCalibrationFromClipboard(); });
    connect(copyImageAction, &QAction::triggered, this,
            [this] { copyCalibrationAsImage(); });
    connect(openBinAction, &QAction::triggered, this, [this] { openBinary(); });
    connect(loadMapAction, &QAction::triggered, this, [this] { loadJ7Map(); });
    connect(loadA2lAction, &QAction::triggered, this, [this] { loadA2lMap(); });
    connect(saveAction, &QAction::triggered, this, [this] { saveBinary(); });
    connect(saveAsAction, &QAction::triggered, this, [this] { saveBinaryAs(); });
    connect(exitAction, &QAction::triggered, this, [this] { close(); });
    connect(compareAction_, &QAction::triggered, this, [this](bool checked) {
        if (checked)
            compareFirmwares();
        else
            setComparisonMode(false);
    });
    connect(pasteFromFileAction_, &QAction::triggered, this,
            [this] { pasteCalibrationFromFile(); });
    connect(pasteFromComparedAction_, &QAction::triggered, this,
            [this] { pasteCalibrationFromCompared(); });
    connect(exportCalibrationAction_, &QAction::triggered, this,
            [this] { exportCalibrationToCte(); });
    connect(importCalibrationAction_, &QAction::triggered, this,
            [this] { importCalibrationFromCte(); });
    connect(resampleCalibrationAction_, &QAction::triggered, this,
            [this] { resampleCalibrationByChain(); });
    connect(splitFileAction, &QAction::triggered, this, [this] { splitBinaryFile(); });
    connect(mergeFilesAction, &QAction::triggered, this, [this] { mergeBinaryFiles(); });
    updateCommandActions();
}

void MainWindow::updateCommandActions()
{
    const bool targetSelected = document_.isOpen() && activeCalibrationIndex_ >= 0
        && activeCalibrationIndex_ < visibleCalibrations_.size();
    bool targetEditable = false;
    if (targetSelected) {
        const auto &target = visibleCalibrations_.at(activeCalibrationIndex_);
        const bool identity = target.recordKind
            == openj7::CalibrationRecordKind::Identification;
        targetEditable = target.recordKind == openj7::CalibrationRecordKind::Numeric
            ? activeCalibrationEditable_
            : (target.valuesEditable || identity)
                && (!target.hasA2lType || binaryMatchesA2l(target));
    }

    if (compareAction_)
        compareAction_->setEnabled(document_.isOpen());
    if (pasteFromFileAction_)
        pasteFromFileAction_->setEnabled(targetEditable);
    if (pasteFromComparedAction_)
        pasteFromComparedAction_->setEnabled(targetEditable && comparisonMode_
            && comparisonCalibrationIndex_ >= 0
            && comparisonCalibrationIndex_ < comparisonCalibrations_.size());
    const bool cteSupported = targetSelected
        && (visibleCalibrations_.at(activeCalibrationIndex_).recordKind
                == openj7::CalibrationRecordKind::Numeric
            || visibleCalibrations_.at(activeCalibrationIndex_).recordKind
                == openj7::CalibrationRecordKind::Flags);
    if (exportCalibrationAction_)
        exportCalibrationAction_->setEnabled(cteSupported
            && visibleCalibrations_.at(activeCalibrationIndex_).valuesEditable);
    if (importCalibrationAction_)
        importCalibrationAction_->setEnabled(targetEditable && cteSupported);
    if (resampleCalibrationAction_) {
        bool numericTarget = false;
        if (targetSelected)
            numericTarget = visibleCalibrations_.at(activeCalibrationIndex_).recordKind
                == openj7::CalibrationRecordKind::Numeric;
        resampleCalibrationAction_->setEnabled(targetEditable && numericTarget
                                                && comparisonMode_
                                                && !comparisonCalibrations_.isEmpty());
    }
}

bool MainWindow::selectExternalMaps(const QString &binaryPath, bool dualBank,
                                    QString *firstMapPath, QString *secondMapPath)
{
    if (!firstMapPath || !secondMapPath)
        return false;
    firstMapPath->clear();
    secondMapPath->clear();

    const QFileInfo binaryInfo(binaryPath);
    const QStringList directories{binaryInfo.absolutePath(),
                                  QCoreApplication::applicationDirPath(),
                                  QDir::currentPath()};
    const auto j7Files = findMapCandidates(directories,
        {QStringLiteral("*.j7"), QStringLiteral("*.J7")});
    const auto a2lFiles = findMapCandidates(directories,
        {QStringLiteral("*.a2l"), QStringLiteral("*.A2L")});

    QDialog dialog(this);
    dialog.setWindowTitle(dualBank ? QStringLiteral("Карты сравниваемой прошивки")
                                   : QStringLiteral("Карта сравниваемой прошивки"));
    dialog.setMinimumWidth(720);
    auto *layout = new QVBoxLayout(&dialog);
    auto *description = new QLabel(
        dualBank
            ? QStringLiteral("Выберите карту для каждой 64-КБ части. Одну карту можно применить к обеим частям.")
            : QStringLiteral("Выберите найденные рядом с BIN карты или укажите их вручную."),
        &dialog);
    description->setWordWrap(true);
    layout->addWidget(description);

    auto *form = new QFormLayout;
    auto *firstCombo = new QComboBox(&dialog);
    auto *secondCombo = new QComboBox(&dialog);
    QCheckBox *sameMapCheck = nullptr;
    auto addBrowseButton = [this, &dialog, binaryPath](QComboBox *combo,
                                                 const QString &caption,
                                                 const QString &filter) {
        auto *button = new QPushButton(QStringLiteral("Обзор…"), &dialog);
        QObject::connect(button, &QPushButton::clicked, &dialog,
                         [this, combo, &dialog, binaryPath, caption, filter] {
            const QString path = QFileDialog::getOpenFileName(
                this, caption, QFileInfo(binaryPath).absolutePath(), filter);
            if (path.isEmpty())
                return;
            int index = combo->findData(path);
            if (index < 0) {
                combo->addItem(QStringLiteral("%1  —  %2")
                                   .arg(QFileInfo(path).fileName(),
                                        QFileInfo(path).absolutePath()), path);
                index = combo->count() - 1;
                combo->setItemData(index, path, Qt::ToolTipRole);
            }
            combo->setCurrentIndex(index);
        });
        return button;
    };

    if (dualBank) {
        populateAnyMapCombo(firstCombo, j7Files, a2lFiles);
        populateAnyMapCombo(secondCombo, j7Files, a2lFiles);
        auto addBankRow = [&](const QString &label, QComboBox *combo) {
            auto *row = new QWidget(&dialog);
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->addWidget(combo, 1);
            rowLayout->addWidget(addBrowseButton(
                combo, QStringLiteral("Выберите карту калибровок"),
                QStringLiteral("Карты калибровок (*.j7 *.J7 *.a2l *.A2L);;Все файлы (*.*)")));
            form->addRow(label, row);
            return row;
        };
        addBankRow(QStringLiteral("Карта первой части:"), firstCombo);
        QWidget *secondRow = addBankRow(QStringLiteral("Карта второй части:"), secondCombo);
        sameMapCheck = new QCheckBox(
            QStringLiteral("Использовать одну карту для обеих частей"), &dialog);
        sameMapCheck->setChecked(false);
        layout->addWidget(sameMapCheck);
        connect(sameMapCheck, &QCheckBox::toggled, secondRow, &QWidget::setDisabled);
    } else {
        populateMapCombo(firstCombo, j7Files, binaryPath);
        populateMapCombo(secondCombo, a2lFiles, binaryPath);
        auto addMapRow = [&](const QString &label, QComboBox *combo,
                             const QString &caption, const QString &filter) {
            auto *row = new QWidget(&dialog);
            auto *rowLayout = new QHBoxLayout(row);
            rowLayout->setContentsMargins(0, 0, 0, 0);
            rowLayout->addWidget(combo, 1);
            rowLayout->addWidget(addBrowseButton(combo, caption, filter));
            form->addRow(label, row);
        };
        addMapRow(QStringLiteral("Карта .j7:"), firstCombo,
                  QStringLiteral("Выберите карту .j7"),
                  QStringLiteral("Карты .j7 (*.j7 *.J7);;Все файлы (*.*)"));
        addMapRow(QStringLiteral("Карта A2L:"), secondCombo,
                  QStringLiteral("Выберите карту A2L"),
                  QStringLiteral("Карты A2L (*.a2l *.A2L);;Все файлы (*.*)"));
    }
    layout->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel,
                                         Qt::Horizontal, &dialog);
    buttons->button(QDialogButtonBox::Open)->setText(QStringLiteral("Открыть карту"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Отмена"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog,
            [&dialog, firstCombo, secondCombo, dualBank, sameMapCheck] {
        const QString first = firstCombo->currentData().toString();
        const QString second = dualBank && sameMapCheck && sameMapCheck->isChecked()
            ? first : secondCombo->currentData().toString();
        if ((dualBank && first.isEmpty())
            || (!dualBank && first.isEmpty() && second.isEmpty())
            || (dualBank && second.isEmpty())) {
            QMessageBox::warning(&dialog, QStringLiteral("Не выбрана карта"),
                                 QStringLiteral("Выберите карту для всех частей BIN."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return false;

    *firstMapPath = firstCombo->currentData().toString();
    *secondMapPath = dualBank && sameMapCheck && sameMapCheck->isChecked()
        ? *firstMapPath : secondCombo->currentData().toString();
    return dualBank ? !firstMapPath->isEmpty() && !secondMapPath->isEmpty()
                    : !firstMapPath->isEmpty() || !secondMapPath->isEmpty();
}

bool MainWindow::loadExternalFirmware(QString *path,
                                      openj7::BinaryDocument *document,
                                      QVector<openj7::Calibration> *calibrations)
{
    if (!path || !document || !calibrations)
        return false;
    const QString binaryPath = QFileDialog::getOpenFileName(
        this, QStringLiteral("Выберите сравниваемую прошивку"),
        document_.isOpen() ? QFileInfo(document_.path()).absolutePath() : QString(),
        QStringLiteral("Образы прошивки (*.bin *.rom);;Все файлы (*.*)"));
    if (binaryPath.isEmpty())
        return false;

    openj7::BinaryDocument loadedDocument;
    QString error;
    if (!loadedDocument.load(binaryPath, &error)) {
        QMessageBox::critical(this, QStringLiteral("Не удалось открыть вторую прошивку"), error);
        return false;
    }
    constexpr int bankSize = 0x10000;
    const bool dualBank = loadedDocument.bytes().size() == bankSize * 2;
    if (loadedDocument.bytes().size() != bankSize && !dualBank) {
        QMessageBox::warning(
            this, QStringLiteral("Неподдерживаемый размер BIN"),
            QStringLiteral("Для сравнения поддерживаются BIN размером 64 или 128 КБ. "
                           "Размер выбранного файла: %1 байт.")
                .arg(loadedDocument.bytes().size()));
        return false;
    }

    QString firstMap;
    QString secondMap;
    if (!selectExternalMaps(binaryPath, dualBank, &firstMap, &secondMap))
        return false;

    QVector<openj7::Calibration> loadedCalibrations;
    if (dualBank) {
        const auto firstResult = readCalibrationMap(firstMap);
        const auto secondResult = readCalibrationMap(secondMap);
        if (!firstResult.ok() || !secondResult.ok()) {
            QMessageBox::critical(this, QStringLiteral("Ошибка карты сравниваемой прошивки"),
                                  !firstResult.ok() ? firstResult.error : secondResult.error);
            return false;
        }
        for (int bank = 0; bank < 2; ++bank) {
            const auto &result = bank == 0 ? firstResult : secondResult;
            const QString mapPath = bank == 0 ? firstMap : secondMap;
            const quint64 segmentOffset = static_cast<quint64>(bank) * bankSize;
            const QString rootLabel = QStringLiteral("OpenJ7 калибровки %1").arg(bank + 1);
            QVector<openj7::Calibration> bankCalibrations = result.calibrations;
            openj7::CalibrationMapReader::resolveRuntimeAxes(
                bankCalibrations, loadedDocument.bytes().mid(
                    static_cast<int>(segmentOffset), bankSize));
            const bool mapHasSecondIdentity = std::any_of(
                bankCalibrations.cbegin(), bankCalibrations.cend(),
                [](const openj7::Calibration &calibration) {
                    return calibration.recordKind
                            == openj7::CalibrationRecordKind::Identification
                        && calibration.name == QStringLiteral("Идентификационные данные 2");
                });
            for (openj7::Calibration calibration : bankCalibrations) {
                calibration.rootLabel = rootLabel;
                calibration.binarySegmentOffset = segmentOffset;
                if (QFileInfo(mapPath).suffix().compare(QStringLiteral("a2l"),
                                                       Qt::CaseInsensitive) == 0)
                    calibration.expectedBinSha256 = result.expectedBinSha256;
                loadedCalibrations.append(std::move(calibration));
            }
            const int firstIdentity = loadedCalibrations.size();
            appendOpenJ7BinaryIdentification(loadedCalibrations,
                loadedDocument.bytes().mid(static_cast<int>(segmentOffset), bankSize));
            if (mapHasSecondIdentity && loadedCalibrations.size() > firstIdentity + 1)
                loadedCalibrations.removeLast();
            for (int index = firstIdentity;
                 index < loadedCalibrations.size(); ++index) {
                loadedCalibrations[index].rootLabel = rootLabel;
                loadedCalibrations[index].binarySegmentOffset = segmentOffset;
            }
        }
    } else {
        const bool firstIsA2l = QFileInfo(firstMap).suffix()
            .compare(QStringLiteral("a2l"), Qt::CaseInsensitive) == 0;
        const QString j7Path = firstIsA2l ? QString() : firstMap;
        const QString a2lPath = firstIsA2l ? firstMap : secondMap;
        openj7::MapReadResult j7Result;
        openj7::MapReadResult a2lResult;
        if (!j7Path.isEmpty())
            j7Result = readCalibrationMap(j7Path);
        if (!a2lPath.isEmpty())
            a2lResult = readCalibrationMap(a2lPath);
        if ((!j7Path.isEmpty() && !j7Result.ok())
            || (!a2lPath.isEmpty() && !a2lResult.ok())) {
            QMessageBox::critical(this, QStringLiteral("Ошибка карты сравниваемой прошивки"),
                                  !j7Result.ok() ? j7Result.error : a2lResult.error);
            return false;
        }
        loadedCalibrations = !j7Path.isEmpty()
            ? j7Result.calibrations : a2lResult.calibrations;
        if (!a2lPath.isEmpty()) {
            for (auto &calibration : loadedCalibrations) {
                auto match = std::find_if(a2lResult.calibrations.cbegin(),
                                          a2lResult.calibrations.cend(),
                    [&calibration](const openj7::Calibration &candidate) {
                        const int id = calibrationId(calibration);
                        return id >= 0 && id == calibrationId(candidate);
                    });
                if (match != a2lResult.calibrations.cend()
                    && openj7::binaryImageAddress(match->targetAddress)
                        == openj7::binaryImageAddress(calibration.targetAddress)
                    && match->rows == calibration.rows
                    && match->columns == calibration.columns) {
                    calibration.hasA2lType = true;
                    calibration.expectedBinSha256 = a2lResult.expectedBinSha256;
                    mergeAxisMetadata(calibration, *match);
                }
            }
        }
        openj7::CalibrationMapReader::resolveRuntimeAxes(
            loadedCalibrations, loadedDocument.bytes());
        const bool hasSecondIdentity = std::any_of(
            loadedCalibrations.cbegin(), loadedCalibrations.cend(),
            [](const openj7::Calibration &calibration) {
                return calibration.name == QStringLiteral("Идентификационные данные 2")
                    && calibration.recordKind == openj7::CalibrationRecordKind::Identification;
            });
        const int firstIdentity = loadedCalibrations.size();
        appendOpenJ7BinaryIdentification(loadedCalibrations, loadedDocument.bytes());
        if (hasSecondIdentity && loadedCalibrations.size() > firstIdentity + 1)
            loadedCalibrations.removeLast();
    }

    if (loadedCalibrations.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Карта не содержит калибровок"),
                             QStringLiteral("Выбранная карта не содержит доступных записей."));
        return false;
    }
    *path = binaryPath;
    *document = std::move(loadedDocument);
    *calibrations = std::move(loadedCalibrations);
    return true;
}

void MainWindow::compareFirmwares()
{
    if (!document_.isOpen()) {
        QMessageBox::information(this, QStringLiteral("BIN не открыт"),
                                 QStringLiteral("Сначала откройте основную прошивку."));
        compareAction_->setChecked(false);
        return;
    }
    QString path;
    openj7::BinaryDocument externalDocument;
    QVector<openj7::Calibration> externalCalibrations;
    if (!loadExternalFirmware(&path, &externalDocument, &externalCalibrations)) {
        compareAction_->setChecked(comparisonMode_);
        return;
    }

    comparisonBinaryPath_ = path;
    comparisonDocument_ = std::move(externalDocument);
    comparisonCalibrations_ = std::move(externalCalibrations);
    comparisonDualBankImage_ = comparisonDocument_.bytes().size() == 0x20000;
    comparisonCalibrationIndex_ = -1;
    setComparisonMode(true);
    rebuildComparisonTree();
    syncComparisonSelectionToActiveCalibration();
    updateCommandActions();
}

void MainWindow::setComparisonMode(bool enabled)
{
    if (comparisonMode_ == enabled && enabled)
        return;
    if (enabled) {
        comparisonPreviousWidth_ = width();
        comparisonMode_ = true;
        comparisonSplitter_->show();
        comparisonPanel_->show();
        comparisonTree_->show();
        compareAction_->setChecked(true);
        resize(qMax(width() * 2, 2000), height());
        const auto balanceComparisonPanes = [this] {
            if (!comparisonMode_ || !comparisonSplitter_->isVisible())
                return;
            const int availableWidth = mainSplitter_->contentsRect().width();
            const int halfWidth = availableWidth / 2;
            const int treeWidth = 280;
            const int editorWidth = qMax(0, halfWidth - treeWidth);
            mainSplitter_->setSizes({halfWidth, availableWidth - halfWidth});
            primarySplitter_->setSizes({treeWidth, editorWidth});
            comparisonSplitter_->setSizes({editorWidth, treeWidth});
        };
        balanceComparisonPanes();
        QTimer::singleShot(0, this, balanceComparisonPanes);
    } else {
        comparisonMode_ = false;
        compareAction_->setChecked(false);
        comparisonSplitter_->hide();
        comparisonPanel_->hide();
        comparisonTree_->hide();
        comparisonTree_->clear();
        comparisonCalibrations_.clear();
        comparisonDocument_ = openj7::BinaryDocument{};
        comparisonBinaryPath_.clear();
        comparisonCalibrationIndex_ = -1;
        comparisonDetails_->setText(
            QStringLiteral("Выберите калибровку сравниваемой прошивки."));
        comparisonTable_->clear();
        comparisonTable_->setRowCount(0);
        comparisonTable_->setColumnCount(0);
        comparisonFlagsTable_->setRowCount(0);
        comparisonIdentificationTable_->setRowCount(0);
        if (comparisonPreviousWidth_ > 0)
            resize(comparisonPreviousWidth_, height());
        comparisonPreviousWidth_ = 0;
        mainSplitter_->setSizes({mainSplitter_->width(), 0});
        primarySplitter_->setSizes(
            {280, qMax(520, mainSplitter_->width() - 280)});
    }
    updateCommandActions();
}

void MainWindow::rebuildComparisonTree()
{
    comparisonTree_->clear();
    QHash<QString, QTreeWidgetItem *> folders;
    QHash<QString, QTreeWidgetItem *> roots;
    for (int index = 0; index < comparisonCalibrations_.size(); ++index) {
        const auto &calibration = comparisonCalibrations_.at(index);
        const QString rootLabel = calibration.rootLabel.isEmpty()
            ? QStringLiteral("OpenJ7 калибровки") : calibration.rootLabel;
        QTreeWidgetItem *root = roots.value(rootLabel, nullptr);
        if (!root) {
            root = new QTreeWidgetItem(comparisonTree_, {rootLabel});
            roots.insert(rootLabel, root);
            folders.insert(rootLabel, root);
        }
        QStringList path = calibration.path;
        if (path.isEmpty())
            path.append(QStringLiteral("Калибровки"));
        QString parentPath = rootLabel;
        QTreeWidgetItem *parent = root;
        for (const QString &part : path) {
            const QString fullPath = parentPath + QLatin1Char('/') + part;
            auto *folder = folders.value(fullPath, nullptr);
            if (!folder) {
                folder = new QTreeWidgetItem(parent, {part});
                folders.insert(fullPath, folder);
            }
            parent = folder;
            parentPath = fullPath;
        }
        auto *item = new QTreeWidgetItem(parent, {calibration.name});
        item->setData(0, kCalibrationIndexRole, index);
        item->setIcon(0, calibrationIcon(calibration));
        item->setToolTip(0, QStringLiteral("ID: %1 · %2")
            .arg(calibrationId(calibration) >= 0
                     ? QString::number(calibrationId(calibration))
                     : QStringLiteral("нет"), calibrationShapeType(calibration)));
    }
    comparisonTree_->collapseAll();
    comparisonTree_->resizeColumnToContents(0);
}

void MainWindow::syncComparisonSelectionToActiveCalibration()
{
    if (!comparisonMode_ || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;

    QString ignoredError;
    const int matchingIndex = findCalibrationById(
        visibleCalibrations_.at(activeCalibrationIndex_), comparisonCalibrations_,
        &ignoredError);
    if (matchingIndex < 0)
        return;

    QTreeWidgetItemIterator iterator(comparisonTree_);
    while (*iterator) {
        if ((*iterator)->data(0, kCalibrationIndexRole).toInt() == matchingIndex
            && (*iterator)->data(0, kCalibrationIndexRole).isValid()) {
            for (QTreeWidgetItem *parent = (*iterator)->parent(); parent;
                 parent = parent->parent())
                parent->setExpanded(true);
            comparisonTree_->setCurrentItem(*iterator);
            return;
        }
        ++iterator;
    }
}

void MainWindow::showComparisonCalibration(QTreeWidgetItem *item)
{
    comparisonCalibrationIndex_ = -1;
    comparisonTable_->clear();
    comparisonTable_->setRowCount(0);
    comparisonTable_->setColumnCount(0);
    comparisonFlagsTable_->setRowCount(0);
    comparisonIdentificationTable_->setRowCount(0);
    if (!item || !item->data(0, kCalibrationIndexRole).isValid()) {
        comparisonDetails_->setText(
            QStringLiteral("Выберите калибровку сравниваемой прошивки."));
        updateCommandActions();
        return;
    }
    const int index = item->data(0, kCalibrationIndexRole).toInt();
    if (index < 0 || index >= comparisonCalibrations_.size())
        return;
    comparisonCalibrationIndex_ = index;
    const auto &calibration = comparisonCalibrations_.at(index);
    const int id = calibrationId(calibration);
    comparisonDetails_->setText(
        QStringLiteral("%1\nID: %2 · тип: %3 · адрес: 0x%4 · BIN: %5")
            .arg(calibration.name,
                 id >= 0 ? QString::number(id) : QStringLiteral("не указан"),
                 calibrationShapeType(calibration),
                 QString::number(calibration.targetAddress, 16)
                     .rightJustified(4, QLatin1Char('0')).toUpper(),
                 QFileInfo(comparisonBinaryPath_).fileName()));
    const quint32 comparisonBinAddress = openj7::binaryImageAddress(
        calibration.targetAddress);
    if (comparisonBinAddress != calibration.targetAddress)
        comparisonDetails_->setText(comparisonDetails_->text()
            + QStringLiteral("\nСмещение в BIN: 0x%1")
                .arg(comparisonBinAddress, 4, 16, QLatin1Char('0')).toUpper());
    if (calibration.recordKind == openj7::CalibrationRecordKind::Numeric
        && (calibration.rows > 1 || calibration.columns > 1)) {
        comparisonDetails_->setText(comparisonDetails_->text()
            + (calibration.hasUsableValueConversion()
                ? QStringLiteral("\nТаблица и график показывают физические значения.")
                : QStringLiteral("\nКарта не содержит конверсии значений; показаны коды BIN.")));
    }
    if (!sourceCalibrationMatchesBinary(calibration, comparisonDocument_,
                                        comparisonDualBankImage_))
        comparisonDetails_->setText(comparisonDetails_->text()
            + QStringLiteral("\nBIN не соответствует SHA-256, указанному в A2L."));

    if (calibration.recordKind == openj7::CalibrationRecordKind::Numeric) {
        const int rows = qBound(1, calibration.rows, 255);
        const int columns = qBound(1, calibration.columns, 255);
        QVector<qint64> values;
        values.reserve(rows * columns);
        bool readOk = true;
        for (int cell = 0; cell < rows * columns; ++cell) {
            quint64 offset = 0;
            qint64 value = 0;
            QString error;
            if (!externalCellOffset(calibration, cell, comparisonDocument_, &offset)
                || !comparisonDocument_.readCell(offset, calibration.elementWidth,
                    calibration.storage, &value, nullptr, &error)) {
                readOk = false;
                break;
            }
            values.append(value);
        }
        if (!readOk) {
            comparisonDetails_->setText(comparisonDetails_->text()
                + QStringLiteral("\nНе удалось прочитать все значения калибровки."));
            comparisonPlot_->setData(1, 1, {}, false, 0, 0, {});
            comparisonViewStack_->setCurrentWidget(comparisonMapPage_);
            updateCommandActions();
            return;
        }
        QVector<double> displayValues;
        displayValues.reserve(values.size());
        for (const qint64 raw : values)
            displayValues.append(calibrationDisplayValue(calibration, raw));
        const auto displayRange = calibrationDisplayRange(calibration);
        const qint64 minimum = storageMinimum(calibration.storage,
                                              calibration.elementWidth);
        const qint64 maximum = storageMaximum(calibration.storage,
                                              calibration.elementWidth);
        comparisonPlot_->setData(rows, columns, displayValues, false,
            displayRange.first, displayRange.second, {},
            calibration.xAxisLabel, calibration.yAxisLabel, calibration.valueAxisLabel,
            calibration.xAxisValues, calibration.yAxisValues);

        if (rows == 1 && columns == 1) {
            const qint64 value = values.first();
            comparisonScalarMinimum_->setText(QString::number(minimum));
            comparisonScalarMaximum_->setText(QString::number(maximum));
            comparisonScalarCurrent_->setText(QString::number(value));
            comparisonScalarPrevious_->setText(QString::number(value));
            comparisonScalarProgress_->setRange(static_cast<int>(minimum),
                                                static_cast<int>(maximum));
            comparisonScalarProgress_->setValue(static_cast<int>(value));
            comparisonViewStack_->setCurrentWidget(comparisonScalarPage_);
            comparisonMapViewBar_->hide();
            comparisonPlotControls_->hide();
        } else {
            comparisonTable_->setRowCount(rows);
            comparisonTable_->setColumnCount(columns);
            for (int column = 0; column < columns; ++column) {
                auto *header = new QTableWidgetItem(axisCellText(
                    calibration.xAxisValues, column, columns));
                if (!calibration.xAxisLabel.isEmpty())
                    header->setToolTip(calibration.xAxisValues.size() == columns
                        ? calibration.xAxisLabel
                        : calibration.xAxisLabel
                            + QStringLiteral(" · физические координаты не заданы"));
                comparisonTable_->setHorizontalHeaderItem(column, header);
            }
            for (int row = 0; row < rows; ++row) {
                auto *header = new QTableWidgetItem(axisCellText(
                    calibration.yAxisValues, row, rows));
                if (!calibration.yAxisLabel.isEmpty())
                    header->setToolTip(calibration.yAxisValues.size() == rows
                        ? calibration.yAxisLabel
                        : calibration.yAxisLabel
                            + QStringLiteral(" · физические координаты не заданы"));
                comparisonTable_->setVerticalHeaderItem(row, header);
            }

            const auto bounds = std::minmax_element(displayValues.cbegin(),
                                                    displayValues.cend());
            for (int row = 0; row < rows; ++row) {
                for (int column = 0; column < columns; ++column) {
                    const double value = displayValues.at(row * columns + column);
                    auto *cell = new QTableWidgetItem(QString::number(value, 'g', 8));
                    cell->setTextAlignment(Qt::AlignCenter);
                    if (rows > 1)
                        cell->setBackground(calibrationColor(value, *bounds.first,
                                                             *bounds.second));
                    comparisonTable_->setItem(row, column, cell);
                }
            }
            comparisonTable_->resizeColumnsToContents();
            const bool hasSlices = rows > 1 && columns > 1;
            comparisonPlotViewButton_->setText(
                hasSlices ? QStringLiteral("Поверхность") : QStringLiteral("График"));
            {
                const QSignalBlocker sliderBlocker(comparisonSliceSlider_);
                comparisonSliceSlider_->setRange(0, hasSlices ? rows - 1 : 0);
                comparisonSliceSlider_->setValue(qBound(
                    0, sliceSlider_->value(), comparisonSliceSlider_->maximum()));
            }
            comparisonSliceLabel_->setText(
                QStringLiteral("Срез: %1").arg(comparisonSliceSlider_->value()));
            comparisonSliceLabel_->setVisible(hasSlices);
            comparisonSliceSlider_->setVisible(hasSlices);
            comparisonPlot3dCheck_->setVisible(hasSlices);
            {
                const QSignalBlocker checkBlocker(comparisonPlot3dCheck_);
                comparisonPlot3dCheck_->setChecked(plot3dCheck_->isChecked());
            }
            comparisonPlot_->setThreeDimensional(plot3dCheck_->isChecked());
            comparisonPlot_->setSliceIndex(comparisonSliceSlider_->value());
            comparisonViewStack_->setCurrentWidget(comparisonMapPage_);
            comparisonMapViewBar_->show();
            comparisonPlotControls_->setVisible(plotViewButton_->isChecked() && hasSlices);
            setComparisonMapView(plotViewButton_->isChecked());
        }
    } else if (calibration.recordKind == openj7::CalibrationRecordKind::Flags) {
        comparisonViewStack_->setCurrentWidget(comparisonFlagsTable_);
        for (int slot = 0; slot < calibration.flagAddresses.size(); ++slot) {
            const quint32 address = calibration.flagAddresses.at(slot);
            if (address == 0 || address == 0xFFFFFFFFu)
                continue;
            qint64 byteValue = 0;
            const quint64 offset = calibration.binarySegmentOffset
                + openj7::binaryImageAddress(address);
            if (!comparisonDocument_.readCell(offset, 1,
                    openj7::StorageKind::UInt8, &byteValue, nullptr, nullptr))
                continue;
            for (int bit = 0; bit < 8; ++bit) {
                const int labelIndex = slot * 8 + bit;
                if (labelIndex >= calibration.flagLabels.size()
                    || calibration.flagLabels.at(labelIndex).trimmed().isEmpty())
                    continue;
                auto *flagItem = new QTableWidgetItem(
                    calibration.flagLabels.at(labelIndex).trimmed());
                flagItem->setFlags((flagItem->flags() & ~(Qt::ItemIsEditable
                                                          | Qt::ItemIsUserCheckable))
                                   | Qt::ItemIsEnabled);
                flagItem->setCheckState(byteValue & (1 << bit)
                                            ? Qt::Checked : Qt::Unchecked);
                flagItem->setToolTip(QStringLiteral("BIN 0x%1, бит %2")
                    .arg(address, 4, 16, QLatin1Char('0')).arg(bit).toUpper());
                comparisonFlagsTable_->insertRow(comparisonFlagsTable_->rowCount());
                comparisonFlagsTable_->setItem(comparisonFlagsTable_->rowCount() - 1,
                                               0, flagItem);
            }
        }
        comparisonFlagsTable_->resizeRowsToContents();
        comparisonMapViewBar_->hide();
        comparisonPlotControls_->hide();
    } else {
        comparisonViewStack_->setCurrentWidget(comparisonIdentificationTable_);
        QTextCodec *codec = QTextCodec::codecForName("Windows-1251");
        for (const auto &field : calibration.identificationFields) {
            quint32 address = 0;
            const int row = comparisonIdentificationTable_->rowCount();
            comparisonIdentificationTable_->insertRow(row);
            auto *nameItem = new QTableWidgetItem(field.name);
            nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
            comparisonIdentificationTable_->setItem(row, 0, nameItem);
            QString valueText;
            if (!resolvedIdentityAddress(field, &address) || field.length <= 0) {
                valueText = QStringLiteral("недоступно");
            } else {
                const quint64 base = static_cast<quint64>(binaryBase_->value());
                const quint32 imageAddress = openj7::binaryImageAddress(address);
                const quint64 offset = imageAddress >= base
                    ? calibration.binarySegmentOffset + imageAddress - base
                    : std::numeric_limits<quint64>::max();
                if (offset > static_cast<quint64>(comparisonDocument_.bytes().size())
                    || static_cast<quint64>(field.length)
                        > static_cast<quint64>(comparisonDocument_.bytes().size()) - offset) {
                    valueText = QStringLiteral("вне BIN");
                } else {
                    const QByteArray raw = comparisonDocument_.bytes().mid(
                        static_cast<int>(offset), field.length);
                    valueText = codec ? codec->toUnicode(raw) : QString::fromLatin1(raw);
                    valueText.remove(QChar::Null);
                    valueText = valueText.trimmed();
                    nameItem->setToolTip(QStringLiteral("BIN 0x%1")
                        .arg(address, 4, 16, QLatin1Char('0')).toUpper());
                }
            }
            auto *valueEdit = new QLineEdit(comparisonIdentificationTable_);
            valueEdit->setFrame(true);
            valueEdit->setReadOnly(true);
            valueEdit->setText(valueText);
            valueEdit->setMaxLength(qMax(0, field.length));
            comparisonIdentificationTable_->setCellWidget(row, 1, valueEdit);
        }
        comparisonIdentificationTable_->resizeColumnsToContents();
        comparisonMapViewBar_->hide();
        comparisonPlotControls_->hide();
    }
    updateCommandActions();
}

int MainWindow::findCalibrationById(const openj7::Calibration &calibration,
                                    const QVector<openj7::Calibration> &candidates,
                                    QString *error) const
{
    const int id = calibrationId(calibration);
    if (id < 0) {
        if (error)
            *error = QStringLiteral("У выбранной калибровки нет ID для поиска в другой карте.");
        return -1;
    }
    bool hasBankQualifiedCandidate = false;
    if (!calibration.rootLabel.isEmpty()) {
        hasBankQualifiedCandidate = std::any_of(
            candidates.cbegin(), candidates.cend(), [&calibration, id](const auto &candidate) {
                return calibrationId(candidate) == id && !candidate.rootLabel.isEmpty();
            });
    }
    int found = -1;
    for (int index = 0; index < candidates.size(); ++index) {
        const auto &candidate = candidates.at(index);
        if (calibrationId(candidate) != id
            || (hasBankQualifiedCandidate && candidate.rootLabel != calibration.rootLabel))
            continue;
        if (found >= 0) {
            if (error)
                *error = QStringLiteral("В выбранной карте найдено несколько калибровок с ID %1.")
                    .arg(id);
            return -1;
        }
        found = index;
    }
    if (found < 0 && error)
        *error = QStringLiteral("Калибровка с ID %1 в выбранной прошивке не найдена.").arg(id);
    return found;
}

bool MainWindow::calibrationTypesMatch(const openj7::Calibration &target,
                                       const openj7::Calibration &source,
                                       QString *error) const
{
    auto reject = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (target.recordKind != source.recordKind)
        return reject(QStringLiteral("Типы записей калибровок различаются."));
    if (target.recordKind == openj7::CalibrationRecordKind::Numeric) {
        const QString targetType = calibrationShapeType(target);
        const QString sourceType = calibrationShapeType(source);
        if (targetType != sourceType)
            return reject(QStringLiteral("Типы калибровок различаются: %1 и %2.")
                .arg(targetType, sourceType));
        if (target.rows != source.rows || target.columns != source.columns)
            return reject(QStringLiteral("Размеры калибровок различаются (%1 × %2 и %3 × %4).")
                .arg(target.rows).arg(target.columns).arg(source.rows).arg(source.columns));
        if ((target.elementWidth != 1 && target.elementWidth != 2)
            || (source.elementWidth != 1 && source.elementWidth != 2))
            return reject(QStringLiteral("Размер элемента калибровки не поддерживается."));
        return true;
    }
    if (target.recordKind == openj7::CalibrationRecordKind::Flags) {
        if (target.flagLabels.size() != source.flagLabels.size()
            || target.flagAddresses.size() != source.flagAddresses.size())
            return reject(QStringLiteral("Структура страниц флагов различается."));
        for (int index = 0; index < target.flagLabels.size(); ++index) {
            if (target.flagLabels.at(index) != source.flagLabels.at(index))
                return reject(QStringLiteral("Подписи или порядок флагов различаются."));
        }
        return true;
    }
    if (target.identificationFields.size() != source.identificationFields.size())
        return reject(QStringLiteral("Количество полей идентификации различается."));
    for (int index = 0; index < target.identificationFields.size(); ++index) {
        const auto &targetField = target.identificationFields.at(index);
        const auto &sourceField = source.identificationFields.at(index);
        if (targetField.name != sourceField.name || targetField.length != sourceField.length)
            return reject(QStringLiteral("Состав полей идентификации различается."));
    }
    return true;
}

bool MainWindow::externalCellOffset(const openj7::Calibration &calibration, int index,
                                    const openj7::BinaryDocument &document,
                                    quint64 *offset) const
{
    const int count = qBound(1, calibration.rows, 255)
        * qBound(1, calibration.columns, 255);
    if (index < 0 || index >= count
        || calibration.recordKind != openj7::CalibrationRecordKind::Numeric
        || (calibration.elementWidth != 1 && calibration.elementWidth != 2))
        return false;
    const quint64 stride = calibration.storage == openj7::StorageKind::UInt16Separated
        ? 1u : static_cast<quint64>(calibration.elementWidth);
    const quint64 addressOffset = calibration.binarySegmentOffset
        + openj7::binaryImageAddress(calibration.targetAddress)
        + static_cast<quint64>(index) * stride;
    quint64 last = addressOffset;
    if (calibration.storage == openj7::StorageKind::UInt16Separated)
        last += 0x100u;
    else if (calibration.elementWidth == 2)
        ++last;
    if (last >= static_cast<quint64>(document.bytes().size()))
        return false;
    if (offset)
        *offset = addressOffset;
    return true;
}

bool MainWindow::sourceCalibrationMatchesBinary(
    const openj7::Calibration &calibration,
    const openj7::BinaryDocument &document, bool dualBank) const
{
    if (!calibration.hasA2lType || calibration.expectedBinSha256.isEmpty())
        return true;
    if (!dualBank)
        return calibration.expectedBinSha256.contains(document.sha256(), Qt::CaseInsensitive);
    constexpr quint64 bankSize = 0x10000u;
    const quint64 offset = calibration.binarySegmentOffset;
    if (offset > static_cast<quint64>(document.bytes().size())
        || bankSize > static_cast<quint64>(document.bytes().size()) - offset)
        return false;
    const QByteArray bankBytes = document.bytes().mid(static_cast<int>(offset),
                                                       static_cast<int>(bankSize));
    const QString bankHash = QString::fromLatin1(
        QCryptographicHash::hash(bankBytes, QCryptographicHash::Sha256).toHex().toUpper());
    return calibration.expectedBinSha256.contains(bankHash, Qt::CaseInsensitive);
}

bool MainWindow::transferCalibration(const openj7::Calibration &target,
                                     const openj7::Calibration &source,
                                     const openj7::BinaryDocument &sourceDocument,
                                     bool sourceIsDualBank,
                                     const QVector<int> &selectedCells)
{
    if (!document_.isOpen() || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return false;
    if (!target.valuesEditable
        && target.recordKind != openj7::CalibrationRecordKind::Identification) {
        QMessageBox::warning(this, QStringLiteral("Калибровка только для чтения"),
                             QStringLiteral("Выбранную калибровку нельзя редактировать."));
        return false;
    }
    if (target.recordKind == openj7::CalibrationRecordKind::Numeric
        && !activeCalibrationEditable_) {
        QMessageBox::warning(this, QStringLiteral("Калибровка только для чтения"),
                             QStringLiteral("Основная калибровка не прошла проверку типа данных."));
        return false;
    }
    if (target.hasA2lType && !binaryMatchesA2l(target)) {
        QMessageBox::warning(this, QStringLiteral("Карта не соответствует BIN"),
                             QStringLiteral("A2L не подтверждает выбранную основную прошивку."));
        return false;
    }
    if (!sourceCalibrationMatchesBinary(source, sourceDocument, sourceIsDualBank)) {
        QMessageBox::warning(this, QStringLiteral("Карта не соответствует BIN"),
                             QStringLiteral("A2L не подтверждает выбранную сравниваемую прошивку."));
        return false;
    }
    QString mismatch;
    if (!calibrationTypesMatch(target, source, &mismatch)) {
        QMessageBox::warning(this, QStringLiteral("Типы калибровок не совпадают"), mismatch);
        return false;
    }

    if (target.recordKind == openj7::CalibrationRecordKind::Numeric) {
        QVector<QPair<int, qint64>> changes;
        const int count = target.rows * target.columns;
        QVector<int> cellsToCopy = selectedCells;
        if (cellsToCopy.isEmpty()) {
            cellsToCopy.reserve(count);
            for (int index = 0; index < count; ++index)
                cellsToCopy.append(index);
        }
        changes.reserve(cellsToCopy.size());
        const qint64 minimum = storageMinimum(target.storage, target.elementWidth);
        const qint64 maximum = storageMaximum(target.storage, target.elementWidth);
        QSet<int> seenCells;
        for (const int index : cellsToCopy) {
            if (index < 0 || index >= count || seenCells.contains(index)) {
                QMessageBox::warning(this, QStringLiteral("Неверное выделение"),
                    QStringLiteral("В выделении есть повторная или недоступная ячейка."));
                return false;
            }
            seenCells.insert(index);
            quint64 sourceOffset = 0;
            qint64 value = 0;
            QString error;
            if (!externalCellOffset(source, index, sourceDocument, &sourceOffset)
                || !sourceDocument.readCell(sourceOffset, source.elementWidth,
                    source.storage, &value, nullptr, &error)
                || !document_.readCell(cellOffset(target, index), target.elementWidth,
                    target.storage, nullptr, nullptr, &error)) {
                QMessageBox::warning(this, QStringLiteral("Калибровка не прочитана"),
                    error.isEmpty() ? QStringLiteral("Адрес значения выходит за BIN.") : error);
                return false;
            }
            if (value < minimum || value > maximum) {
                QMessageBox::warning(this, QStringLiteral("Значение вне диапазона"),
                    QStringLiteral("Значение %1 нельзя записать в выбранный тип данных.")
                        .arg(value));
                return false;
            }
            changes.append(qMakePair(index, value));
        }
        return writeCalibrationRawValues(changes);
    }

    const quint64 primaryBase = static_cast<quint64>(binaryBase_->value());
    auto primaryAddressOffset = [this, &target, primaryBase](quint32 address,
                                                              quint64 *offset) {
        address = openj7::binaryImageAddress(address);
        if (address < primaryBase)
            return false;
        const quint64 candidate = target.binarySegmentOffset + address - primaryBase;
        if (candidate >= static_cast<quint64>(document_.bytes().size()))
            return false;
        *offset = candidate;
        return true;
    };
    auto sourceAddressOffset = [&source, &sourceDocument](quint32 address,
                                                          int length,
                                                          quint64 *offset) {
        address = openj7::binaryImageAddress(address);
        const quint64 candidate = source.binarySegmentOffset + address;
        if (length < 0 || candidate > static_cast<quint64>(sourceDocument.bytes().size())
            || static_cast<quint64>(length)
                > static_cast<quint64>(sourceDocument.bytes().size()) - candidate)
            return false;
        *offset = candidate;
        return true;
    };
    QVector<quint64> targetOffsets;
    QVector<quint8> replacementBytes;
    if (target.recordKind == openj7::CalibrationRecordKind::Flags) {
        QHash<quint64, quint8> updatedBytes;
        for (int slot = 0; slot < target.flagAddresses.size(); ++slot) {
            const quint32 targetAddress = target.flagAddresses.at(slot);
            const quint32 sourceAddress = source.flagAddresses.at(slot);
            for (int bit = 0; bit < 8; ++bit) {
                const int labelIndex = slot * 8 + bit;
                if (labelIndex >= target.flagLabels.size()
                    || target.flagLabels.at(labelIndex).trimmed().isEmpty())
                    continue;
                if (targetAddress == 0 || targetAddress == 0xFFFFFFFFu
                    || sourceAddress == 0 || sourceAddress == 0xFFFFFFFFu) {
                    QMessageBox::warning(this, QStringLiteral("Страница флагов неполная"),
                        QStringLiteral("Для одного из именованных флагов нет адреса в BIN."));
                    return false;
                }
                quint64 targetOffset = 0;
                quint64 sourceOffset = 0;
                if (!primaryAddressOffset(targetAddress, &targetOffset)
                    || !sourceAddressOffset(sourceAddress, 1, &sourceOffset)) {
                    QMessageBox::warning(this, QStringLiteral("Адрес флага вне BIN"),
                                         QStringLiteral("Не удалось проверить адреса флагов."));
                    return false;
                }
                qint64 sourceByte = 0;
                if (!sourceDocument.readCell(sourceOffset, 1,
                        openj7::StorageKind::UInt8, &sourceByte, nullptr, nullptr)) {
                    QMessageBox::warning(this, QStringLiteral("Флаг не прочитан"),
                                         QStringLiteral("Адрес флага выходит за BIN."));
                    return false;
                }
                if (!updatedBytes.contains(targetOffset)) {
                    qint64 currentByte = 0;
                    if (!document_.readCell(targetOffset, 1,
                            openj7::StorageKind::UInt8, &currentByte, nullptr, nullptr)) {
                        QMessageBox::warning(this, QStringLiteral("Флаг не прочитан"),
                                             QStringLiteral("Адрес флага выходит за BIN."));
                        return false;
                    }
                    updatedBytes.insert(targetOffset, static_cast<quint8>(currentByte));
                }
                quint8 byte = updatedBytes.value(targetOffset);
                const quint8 mask = static_cast<quint8>(1u << bit);
                if ((sourceByte & mask) != 0)
                    byte |= mask;
                else
                    byte &= static_cast<quint8>(~mask);
                updatedBytes[targetOffset] = byte;
            }
        }
        for (auto it = updatedBytes.cbegin(); it != updatedBytes.cend(); ++it) {
            targetOffsets.append(it.key());
            replacementBytes.append(it.value());
        }
    } else {
        for (int index = 0; index < target.identificationFields.size(); ++index) {
            const auto &targetField = target.identificationFields.at(index);
            const auto &sourceField = source.identificationFields.at(index);
            quint32 targetAddress = 0;
            quint32 sourceAddress = 0;
            quint64 targetOffset = 0;
            quint64 sourceOffset = 0;
            if (!resolvedIdentityAddress(targetField, &targetAddress)
                || !resolvedIdentityAddress(sourceField, &sourceAddress)
                || !primaryAddressOffset(targetAddress, &targetOffset)
                || !sourceAddressOffset(sourceAddress, sourceField.length, &sourceOffset)
                || targetField.length <= 0
                || static_cast<quint64>(targetField.length)
                    > static_cast<quint64>(document_.bytes().size()) - targetOffset) {
                QMessageBox::warning(this, QStringLiteral("Поле идентификации недоступно"),
                    QStringLiteral("Не удалось безопасно сопоставить поле «%1».")
                        .arg(targetField.name));
                return false;
            }
            for (int byte = 0; byte < targetField.length; ++byte) {
                targetOffsets.append(targetOffset + static_cast<quint64>(byte));
                replacementBytes.append(static_cast<quint8>(
                    sourceDocument.bytes().at(static_cast<int>(sourceOffset + byte))));
            }
        }
    }

    if (targetOffsets.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Калибровка не вставлена"),
                             QStringLiteral("В выбранной записи нет данных для копирования."));
        return false;
    }
    const ByteSnapshot before = captureBytes(targetOffsets);
    QString error;
    for (int index = 0; index < targetOffsets.size(); ++index) {
        if (!document_.writeCell(targetOffsets.at(index), 1,
                openj7::StorageKind::UInt8, replacementBytes.at(index), &error)) {
            for (const auto &entry : before)
                document_.writeCell(entry.first, 1, openj7::StorageKind::UInt8,
                                    entry.second, nullptr);
            QMessageBox::warning(this, QStringLiteral("Калибровка не вставлена"), error);
            return false;
        }
    }
    recordByteChanges(before);
    showCalibration(tree_->currentItem());
    updateStatus();
    updateWindowTitle();
    return true;
}

void MainWindow::pasteCalibrationFromFile()
{
    if (activeCalibrationIndex_ < 0 || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    QString path;
    openj7::BinaryDocument sourceDocument;
    QVector<openj7::Calibration> sourceCalibrations;
    if (!loadExternalFirmware(&path, &sourceDocument, &sourceCalibrations))
        return;
    Q_UNUSED(path);
    QString error;
    const int sourceIndex = findCalibrationById(
        visibleCalibrations_.at(activeCalibrationIndex_), sourceCalibrations, &error);
    if (sourceIndex < 0) {
        QMessageBox::warning(this, QStringLiteral("Калибровка не найдена"), error);
        return;
    }
    const auto target = visibleCalibrations_.at(activeCalibrationIndex_);
    if (transferCalibration(target, sourceCalibrations.at(sourceIndex), sourceDocument,
                            sourceDocument.bytes().size() == 0x20000)) {
        statusBar()->showMessage(QStringLiteral("Калибровка с ID %1 вставлена из другого файла")
            .arg(calibrationId(target)), 5000);
    }
}

void MainWindow::pasteCalibrationFromCompared()
{
    if (!comparisonMode_ || comparisonCalibrationIndex_ < 0
        || comparisonCalibrationIndex_ >= comparisonCalibrations_.size()
        || activeCalibrationIndex_ < 0 || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto target = visibleCalibrations_.at(activeCalibrationIndex_);
    const auto source = comparisonCalibrations_.at(comparisonCalibrationIndex_);
    const QVector<int> selectedCells = target.recordKind
            == openj7::CalibrationRecordKind::Numeric
        ? selectedPointIndices_ : QVector<int>{};
    if (transferCalibration(target, source, comparisonDocument_, comparisonDualBankImage_,
                            selectedCells))
        statusBar()->showMessage(
            selectedCells.isEmpty()
                ? QStringLiteral("Калибровка «%1» вставлена из сравниваемой прошивки.")
                      .arg(target.name)
                : QStringLiteral("Из сравниваемой прошивки вставлено точек: %1.")
                      .arg(selectedCells.size()),
            5000);
}

bool MainWindow::maybeSave()
{
    if (!document_.isDirty())
        return true;

    const auto answer = QMessageBox::question(
        this, QStringLiteral("Несохранённые изменения"),
        QStringLiteral("Сохранить изменения BIN?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
        QMessageBox::Save);
    if (answer == QMessageBox::Cancel)
        return false;
    if (answer == QMessageBox::Save) {
        saveBinary();
        return !document_.isDirty();
    }
    return true;
}

void MainWindow::openBinary()
{
    if (!maybeSave())
        return;
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Открыть BIN"), QString(),
        QStringLiteral("Образы прошивки (*.bin *.rom);;Все файлы (*.*)"));
    if (path.isEmpty())
        return;

    openBinaryFile(path);
}

void MainWindow::openRecentBinary(const QString &path)
{
    if (!maybeSave())
        return;

    openBinaryFile(path);
}

void MainWindow::openBinaryFile(const QString &path)
{
    QString error;
    if (!document_.load(path, &error)) {
        QMessageBox::critical(this, QStringLiteral("Не удалось открыть BIN"), error);
        return;
    }
    setComparisonMode(false);
    undoStack_.clear();
    binarySha256AtOpen_ = document_.sha256();
    dualBankImage_ = document_.bytes().size() == 0x20000;
    dualBankCalibrations_.clear();
    j7Calibrations_.clear();
    a2lCalibrations_.clear();
    a2lExpectedHashes_.clear();
    mapWarnings_.clear();
    hasJ7Map_ = false;
    hasA2lMap_ = false;
    editAnywayCalibrationAddresses_.clear();
    rememberRecentBinary(document_.path());
    rebuildCalibrationTree();
    offerMapsForBinary(document_.path());
    showCalibration(tree_->currentItem());
    updateStatus();
    updateWindowTitle();
}

void MainWindow::updateRecentFilesMenu()
{
    if (!recentFilesMenu_)
        return;

    QSettings settings(QSettings::NativeFormat, QSettings::UserScope,
                       QCoreApplication::organizationName(),
                       QCoreApplication::applicationName());
    recentBinaryFiles_ = settings.value(kRecentBinaryFilesKey).toStringList();
    recentFilesMenu_->clear();

    if (recentBinaryFiles_.isEmpty()) {
        QAction *emptyAction = recentFilesMenu_->addAction(
            QStringLiteral("Нет недавних файлов"));
        emptyAction->setEnabled(false);
        return;
    }

    for (int index = 0; index < recentBinaryFiles_.size(); ++index) {
        const QString path = recentBinaryFiles_.at(index);
        const QFileInfo fileInfo(path);
        const QString fileName = fileInfo.fileName().isEmpty() ? path : fileInfo.fileName();
        QAction *action = recentFilesMenu_->addAction(
            QStringLiteral("&%1  %2").arg(index + 1).arg(fileName));
        action->setToolTip(path);
        action->setStatusTip(path);
        action->setEnabled(fileInfo.exists());
        connect(action, &QAction::triggered, this,
                [this, path] { openRecentBinary(path); });
    }

    recentFilesMenu_->addSeparator();
    QAction *clearAction = recentFilesMenu_->addAction(
        QStringLiteral("Очистить список"));
    connect(clearAction, &QAction::triggered, this, [this] {
        QSettings settings(QSettings::NativeFormat, QSettings::UserScope,
                           QCoreApplication::organizationName(),
                           QCoreApplication::applicationName());
        settings.remove(kRecentBinaryFilesKey);
        settings.sync();
        updateRecentFilesMenu();
    });
}

void MainWindow::rememberRecentBinary(const QString &path)
{
    const QString normalizedPath = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    if (normalizedPath.isEmpty())
        return;

    QSettings settings(QSettings::NativeFormat, QSettings::UserScope,
                       QCoreApplication::organizationName(),
                       QCoreApplication::applicationName());
    const QStringList previousFiles = settings.value(kRecentBinaryFilesKey).toStringList();
    QStringList updatedFiles{normalizedPath};
    for (const QString &previousPath : previousFiles) {
        if (previousPath.compare(normalizedPath, Qt::CaseInsensitive) == 0)
            continue;
        updatedFiles.append(previousPath);
        if (updatedFiles.size() >= kMaximumRecentBinaryFiles)
            break;
    }

    settings.setValue(kRecentBinaryFilesKey, updatedFiles);
    settings.sync();
    updateRecentFilesMenu();
}

void MainWindow::splitBinaryFile()
{
    constexpr int halfSize = 0x10000;
    constexpr int dualSize = halfSize * 2;
    QByteArray sourceBytes;
    QString sourcePath;

    if (document_.isOpen() && document_.bytes().size() == dualSize) {
        sourceBytes = document_.bytes();
        sourcePath = document_.path();
    } else {
        sourcePath = QFileDialog::getOpenFileName(
            this, QStringLiteral("Выберите двухрежимную прошивку"),
            document_.isOpen() ? QFileInfo(document_.path()).absolutePath() : QString(),
            QStringLiteral("Образы BIN (*.bin *.rom);;Все файлы (*.*)"));
        if (sourcePath.isEmpty())
            return;

        QFile sourceFile(sourcePath);
        if (!sourceFile.open(QIODevice::ReadOnly)) {
            QMessageBox::critical(this, QStringLiteral("Не удалось прочитать файл"),
                                  sourceFile.errorString());
            return;
        }
        sourceBytes = sourceFile.readAll();
    }

    if (sourceBytes.size() != dualSize) {
        QMessageBox::warning(
            this, QStringLiteral("Неверный размер двухрежимной прошивки"),
            QStringLiteral("Для разделения нужен BIN размером ровно 128 КБ. Сейчас: %1 байт.")
                .arg(sourceBytes.size()));
        return;
    }

    const QFileInfo sourceInfo(sourcePath);
    const QString firstDefault = sourceInfo.dir().filePath(
        sourceInfo.completeBaseName() + QStringLiteral("1.bin"));
    const QString firstPath = QFileDialog::getSaveFileName(
        this, QStringLiteral("Сохранить первую часть"), firstDefault,
        QStringLiteral("Образы BIN (*.bin);;Все файлы (*.*)"));
    if (firstPath.isEmpty())
        return;

    const QString secondDefault = sourceInfo.dir().filePath(
        sourceInfo.completeBaseName() + QStringLiteral("2.bin"));
    const QString secondPath = QFileDialog::getSaveFileName(
        this, QStringLiteral("Сохранить вторую часть"), secondDefault,
        QStringLiteral("Образы BIN (*.bin);;Все файлы (*.*)"));
    if (secondPath.isEmpty())
        return;

    const auto normalizedPath = [](const QString &path) {
        return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toCaseFolded();
    };
    if (normalizedPath(firstPath) == normalizedPath(secondPath)
        || normalizedPath(firstPath) == normalizedPath(sourcePath)
        || normalizedPath(secondPath) == normalizedPath(sourcePath)) {
        QMessageBox::warning(this, QStringLiteral("Совпадают пути файлов"),
                             QStringLiteral("Выходные файлы должны иметь разные имена и не заменять исходную прошивку."));
        return;
    }

    QString error;
    if (!writeFileAtomically(firstPath, sourceBytes.left(halfSize), &error)) {
        QMessageBox::critical(this, QStringLiteral("Не удалось сохранить первую часть"), error);
        return;
    }
    if (!writeFileAtomically(secondPath, sourceBytes.mid(halfSize, halfSize), &error)) {
        QMessageBox::critical(
            this, QStringLiteral("Не удалось сохранить вторую часть"),
            QStringLiteral("Первая часть уже сохранена в %1.\n%2").arg(firstPath, error));
        return;
    }

    statusBar()->showMessage(QStringLiteral("Части сохранены: %1 и %2")
                                 .arg(QFileInfo(firstPath).fileName(),
                                      QFileInfo(secondPath).fileName()), 5000);
}

void MainWindow::mergeBinaryFiles()
{
    constexpr int halfSize = 0x10000;
    const QString firstPath = QFileDialog::getOpenFileName(
        this, QStringLiteral("Выберите первую часть прошивки"),
        document_.isOpen() ? QFileInfo(document_.path()).absolutePath() : QString(),
        QStringLiteral("Образы BIN (*.bin *.rom);;Все файлы (*.*)"));
    if (firstPath.isEmpty())
        return;

    const QString secondPath = QFileDialog::getOpenFileName(
        this, QStringLiteral("Выберите вторую часть прошивки"),
        QFileInfo(firstPath).absolutePath(),
        QStringLiteral("Образы BIN (*.bin *.rom);;Все файлы (*.*)"));
    if (secondPath.isEmpty())
        return;

    const auto normalizedPath = [](const QString &path) {
        return QDir::cleanPath(QFileInfo(path).absoluteFilePath()).toCaseFolded();
    };
    if (normalizedPath(firstPath) == normalizedPath(secondPath)) {
        QMessageBox::warning(this, QStringLiteral("Выбран один файл дважды"),
                             QStringLiteral("Для объединения выберите два разных файла."));
        return;
    }

    auto readPart = [this, halfSize](const QString &path, QByteArray *bytes) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            QMessageBox::critical(this, QStringLiteral("Не удалось прочитать файл"),
                                  QStringLiteral("%1\n%2").arg(path, file.errorString()));
            return false;
        }
        if (file.size() != halfSize) {
            QMessageBox::warning(
                this, QStringLiteral("Неверный размер части"),
                QStringLiteral("Файл %1 должен быть ровно 64 КБ, сейчас %2 байт.")
                    .arg(QFileInfo(path).fileName()).arg(file.size()));
            return false;
        }
        *bytes = file.readAll();
        return bytes->size() == halfSize;
    };

    QByteArray firstBytes;
    QByteArray secondBytes;
    if (!readPart(firstPath, &firstBytes) || !readPart(secondPath, &secondBytes))
        return;

    const QFileInfo firstInfo(firstPath);
    const QString outputDefault = firstInfo.dir().filePath(
        firstInfo.completeBaseName() + QStringLiteral("_двухрежимка.bin"));
    const QString outputPath = QFileDialog::getSaveFileName(
        this, QStringLiteral("Сохранить объединённую прошивку"), outputDefault,
        QStringLiteral("Образы BIN (*.bin);;Все файлы (*.*)"));
    if (outputPath.isEmpty())
        return;
    if (normalizedPath(outputPath) == normalizedPath(firstPath)
        || normalizedPath(outputPath) == normalizedPath(secondPath)) {
        QMessageBox::warning(this, QStringLiteral("Нельзя заменить исходную часть"),
                             QStringLiteral("Укажите новое имя для объединённой прошивки."));
        return;
    }

    firstBytes.append(secondBytes);
    QString error;
    if (!writeFileAtomically(outputPath, firstBytes, &error)) {
        QMessageBox::critical(this, QStringLiteral("Не удалось сохранить прошивку"), error);
        return;
    }
    statusBar()->showMessage(QStringLiteral("Объединённая прошивка сохранена: %1")
                                 .arg(QFileInfo(outputPath).fileName()), 5000);
}

void MainWindow::loadJ7Map()
{
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Открыть карту калибровок .j7"), QString(),
        QStringLiteral("Карты CTP (*.j7);;Все файлы (*.*)"));
    if (path.isEmpty())
        return;

    loadJ7MapFile(path);
}

bool MainWindow::loadJ7MapFile(const QString &path)
{
    if (dualBankImage_)
        return loadDualMapFiles(path, path);

    const auto result = openj7::CalibrationMapReader::readJ7(path);
    if (!result.ok()) {
        QMessageBox::critical(this, QStringLiteral("Ошибка карты .j7"), result.error);
        return false;
    }
    j7Calibrations_ = result.calibrations;
    editAnywayCalibrationAddresses_.clear();
    hasJ7Map_ = true;
    mapWarnings_ = result.warnings;
    rebuildCalibrationTree();
    updateStatus();
    return true;
}

void MainWindow::loadA2lMap()
{
    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Открыть карту калибровок A2L"), QString(),
        QStringLiteral("Карты A2L (*.a2l *.A2L);;Все файлы (*.*)"));
    if (path.isEmpty())
        return;

    loadA2lMapFile(path);
}

bool MainWindow::loadA2lMapFile(const QString &path)
{
    if (dualBankImage_)
        return loadDualMapFiles(path, path);

    const auto result = openj7::CalibrationMapReader::readA2l(path);
    if (!result.ok()) {
        QMessageBox::critical(this, QStringLiteral("Ошибка карты A2L"), result.error);
        return false;
    }
    a2lCalibrations_ = result.calibrations;
    editAnywayCalibrationAddresses_.clear();
    a2lExpectedHashes_ = result.expectedBinSha256;
    hasA2lMap_ = true;
    mapWarnings_ = result.warnings;
    rebuildCalibrationTree();
    updateStatus();
    return true;
}

void MainWindow::offerMapsForBinary(const QString &binaryPath)
{
    const QFileInfo binaryInfo(binaryPath);
    const QStringList directories{binaryInfo.absolutePath(),
                                  QCoreApplication::applicationDirPath(),
                                  QDir::currentPath()};
    const auto j7Files = findMapCandidates(directories,
        {QStringLiteral("*.j7"), QStringLiteral("*.J7")});
    const auto a2lFiles = findMapCandidates(directories,
        {QStringLiteral("*.a2l"), QStringLiteral("*.A2L")});
    if (dualBankImage_) {
        offerMapsForDualBinary(binaryPath, j7Files, a2lFiles);
        return;
    }
    if (j7Files.isEmpty() && a2lFiles.isEmpty())
        return;

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Карты для BIN"));
    dialog.setMinimumWidth(620);
    auto *layout = new QVBoxLayout(&dialog);
    auto *description = new QLabel(
        QStringLiteral("Выберите карты из папки BIN и каталогов запуска OpenJ7 Studio."),
        &dialog);
    description->setWordWrap(true);
    layout->addWidget(description);

    auto *form = new QFormLayout;
    auto *j7Combo = new QComboBox(&dialog);
    auto *a2lCombo = new QComboBox(&dialog);
    populateMapCombo(j7Combo, j7Files, binaryPath);
    populateMapCombo(a2lCombo, a2lFiles, binaryPath);
    j7Combo->setEnabled(!j7Files.isEmpty());
    a2lCombo->setEnabled(!a2lFiles.isEmpty());
    form->addRow(QStringLiteral("Карта .j7:"), j7Combo);
    form->addRow(QStringLiteral("Карта A2L:"), a2lCombo);
    layout->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel,
                                         Qt::Horizontal, &dialog);
    buttons->button(QDialogButtonBox::Open)->setText(QStringLiteral("Открыть выбранные"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Пропустить"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString j7Path = j7Combo->currentData().toString();
    const QString a2lPath = a2lCombo->currentData().toString();
    if (!j7Path.isEmpty())
        loadJ7MapFile(j7Path);
    if (!a2lPath.isEmpty())
        loadA2lMapFile(a2lPath);
}

void MainWindow::offerMapsForDualBinary(const QString &binaryPath,
                                        const QVector<QFileInfo> &j7Files,
                                        const QVector<QFileInfo> &a2lFiles)
{
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Карты двухрежимной прошивки"));
    dialog.setMinimumWidth(720);
    auto *layout = new QVBoxLayout(&dialog);
    auto *description = new QLabel(
        QStringLiteral("Для каждой части BIN выберите карту калибровок. "
                       "Обе части по 64 КБ показаны отдельно."), &dialog);
    description->setWordWrap(true);
    layout->addWidget(description);

    auto *sameMapCheck = new QCheckBox(
        QStringLiteral("Использовать карту для обеих частей склеенной прошивки"), &dialog);
    sameMapCheck->setChecked(false);
    layout->addWidget(sameMapCheck);

    auto *form = new QFormLayout;
    auto *firstMapCombo = new QComboBox(&dialog);
    auto *secondMapCombo = new QComboBox(&dialog);
    populateAnyMapCombo(firstMapCombo, j7Files, a2lFiles);
    populateAnyMapCombo(secondMapCombo, j7Files, a2lFiles);

    auto addMapRow = [this, &dialog, binaryPath, form](const QString &label,
                                                       QComboBox *combo) {
        auto *row = new QWidget(&dialog);
        auto *rowLayout = new QHBoxLayout(row);
        rowLayout->setContentsMargins(0, 0, 0, 0);
        auto *browseButton = new QPushButton(QStringLiteral("Обзор…"), row);
        rowLayout->addWidget(combo, 1);
        rowLayout->addWidget(browseButton);
        form->addRow(label, row);
        QObject::connect(browseButton, &QPushButton::clicked, &dialog,
                         [combo, &dialog, binaryPath] {
            const QString path = QFileDialog::getOpenFileName(
                &dialog, QStringLiteral("Выберите карту калибровок"),
                QFileInfo(binaryPath).absolutePath(),
                QStringLiteral("Карты калибровок (*.j7 *.J7 *.a2l *.A2L);;Все файлы (*.*)"));
            if (path.isEmpty())
                return;
            int index = combo->findData(path);
            if (index < 0) {
                combo->addItem(QStringLiteral("%1  —  %2")
                                   .arg(QFileInfo(path).fileName(),
                                        QFileInfo(path).absolutePath()), path);
                index = combo->count() - 1;
                combo->setItemData(index, path, Qt::ToolTipRole);
            }
            combo->setCurrentIndex(index);
        });
        return row;
    };
    addMapRow(QStringLiteral("Карта первой части:"), firstMapCombo);
    QWidget *secondMapRow = addMapRow(QStringLiteral("Карта второй части:"), secondMapCombo);
    layout->addLayout(form);
    connect(sameMapCheck, &QCheckBox::toggled, secondMapRow, &QWidget::setDisabled);
    secondMapCombo->setEnabled(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Open | QDialogButtonBox::Cancel,
                                         Qt::Horizontal, &dialog);
    buttons->button(QDialogButtonBox::Open)->setText(QStringLiteral("Открыть карты"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Пропустить"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&dialog, firstMapCombo,
                                                            secondMapCombo, sameMapCheck] {
        const QString firstPath = firstMapCombo->currentData().toString();
        const QString secondPath = sameMapCheck->isChecked()
            ? firstPath : secondMapCombo->currentData().toString();
        if (firstPath.isEmpty() || secondPath.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("Не выбраны обе карты"),
                                 QStringLiteral("Выберите карту для каждой части прошивки."));
            return;
        }
        dialog.accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;
    const QString firstPath = firstMapCombo->currentData().toString();
    const QString secondPath = sameMapCheck->isChecked()
        ? firstPath : secondMapCombo->currentData().toString();
    loadDualMapFiles(firstPath, secondPath);
}

bool MainWindow::loadDualMapFiles(const QString &firstPath, const QString &secondPath)
{
    if (!dualBankImage_ || firstPath.isEmpty() || secondPath.isEmpty())
        return false;

    const auto firstResult = readCalibrationMap(firstPath);
    if (!firstResult.ok()) {
        QMessageBox::critical(this, QStringLiteral("Ошибка карты первой части"),
                              firstResult.error);
        return false;
    }
    const auto secondResult = readCalibrationMap(secondPath);
    if (!secondResult.ok()) {
        QMessageBox::critical(this, QStringLiteral("Ошибка карты второй части"),
                              secondResult.error);
        return false;
    }

    dualBankCalibrations_.clear();
    mapWarnings_ = firstResult.warnings;
    mapWarnings_ += secondResult.warnings;
    const auto appendBank = [this](const openj7::MapReadResult &result,
                                   const QString &mapPath, int bankIndex) {
        const QString rootLabel = QStringLiteral("OpenJ7 калибровки %1").arg(bankIndex + 1);
        const bool isA2l = QFileInfo(mapPath).suffix()
            .compare(QStringLiteral("a2l"), Qt::CaseInsensitive) == 0;
        const quint64 segmentOffset = static_cast<quint64>(bankIndex) * 0x10000u;
        for (const openj7::Calibration &sourceCalibration : result.calibrations) {
            openj7::Calibration calibration = sourceCalibration;
            calibration.rootLabel = rootLabel;
            calibration.binarySegmentOffset = segmentOffset;
            if (isA2l)
                calibration.expectedBinSha256 = result.expectedBinSha256;
            dualBankCalibrations_.append(calibration);
        }
    };
    appendBank(firstResult, firstPath, 0);
    appendBank(secondResult, secondPath, 1);

    hasJ7Map_ = false;
    hasA2lMap_ = false;
    a2lExpectedHashes_.clear();
    editAnywayCalibrationAddresses_.clear();
    rebuildCalibrationTree();
    updateStatus();
    return true;
}

void MainWindow::saveBinary()
{
    if (!document_.isOpen()) {
        QMessageBox::information(this, QStringLiteral("BIN не открыт"),
                                 QStringLiteral("Сначала откройте BIN-файл."));
        return;
    }
    QString error;
    if (!document_.save(&error)) {
        QMessageBox::critical(this, QStringLiteral("Не удалось сохранить BIN"), error);
        return;
    }
    updateStatus();
    updateWindowTitle();
}

void MainWindow::saveBinaryAs()
{
    if (!document_.isOpen()) {
        QMessageBox::information(this, QStringLiteral("BIN не открыт"),
                                 QStringLiteral("Сначала откройте BIN-файл."));
        return;
    }
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("Сохранить BIN как"), document_.path(),
        QStringLiteral("Образы прошивки (*.bin);;Все файлы (*.*)"));
    if (path.isEmpty())
        return;

    QString error;
    if (!document_.saveAs(path, &error)) {
        QMessageBox::critical(this, QStringLiteral("Не удалось сохранить BIN"), error);
        return;
    }
    rememberRecentBinary(document_.path());
    updateStatus();
    updateWindowTitle();
}

bool MainWindow::binaryMatchesA2l(const openj7::Calibration &calibration) const
{
    if (!calibration.hasA2lType || !document_.isOpen())
        return true;

    const QStringList expectedHashes = calibration.expectedBinSha256.isEmpty()
        ? a2lExpectedHashes_ : calibration.expectedBinSha256;
    if (expectedHashes.isEmpty())
        return true;

    if (!dualBankImage_)
        return expectedHashes.contains(binarySha256AtOpen_, Qt::CaseInsensitive);

    constexpr quint64 bankSize = 0x10000u;
    const quint64 offset = calibration.binarySegmentOffset;
    if (offset > static_cast<quint64>(document_.bytes().size())
        || bankSize > static_cast<quint64>(document_.bytes().size()) - offset)
        return false;
    const QByteArray bankBytes = document_.bytes().mid(static_cast<int>(offset),
                                                       static_cast<int>(bankSize));
    const QString bankHash = QString::fromLatin1(
        QCryptographicHash::hash(bankBytes, QCryptographicHash::Sha256).toHex().toUpper());
    return expectedHashes.contains(bankHash, Qt::CaseInsensitive);
}

void MainWindow::rebuildCalibrationTree()
{
    visibleCalibrations_.clear();
    mapWarnings_.removeDuplicates();

    if (dualBankImage_) {
        visibleCalibrations_ = dualBankCalibrations_;
    } else if (hasJ7Map_) {
        visibleCalibrations_ = j7Calibrations_;
        if (hasA2lMap_) {
            for (auto &calibration : visibleCalibrations_) {
                auto match = std::find_if(a2lCalibrations_.cbegin(), a2lCalibrations_.cend(),
                    [&calibration](const openj7::Calibration &candidate) {
                        if (calibration.j7RecordIndex >= 0
                            && candidate.j7RecordIndex == calibration.j7RecordIndex)
                            return true;
                        return candidate.name == calibration.name;
                    });
                if (match == a2lCalibrations_.cend())
                    continue;
                if (openj7::binaryImageAddress(match->targetAddress)
                        != openj7::binaryImageAddress(calibration.targetAddress)
                    || match->rows != calibration.rows
                    || match->columns != calibration.columns) {
                    mapWarnings_.append(QStringLiteral(
                        "A2L и .j7 расходятся по адресу или размерам «%1»; оставлена запись .j7.")
                        .arg(calibration.name));
                    continue;
                }
                mergeAxisMetadata(calibration, *match);
            }
        }
    } else if (hasA2lMap_) {
        visibleCalibrations_ = a2lCalibrations_;
        for (auto &calibration : visibleCalibrations_)
            calibration.path = QStringList{QStringLiteral("A2L")};
    }

    if (document_.isOpen()) {
        if (dualBankImage_) {
            constexpr int bankSize = 0x10000;
            for (int bankIndex = 0; bankIndex < 2; ++bankIndex) {
                const quint64 segmentOffset = static_cast<quint64>(bankIndex) * bankSize;
                if (segmentOffset + bankSize
                    > static_cast<quint64>(document_.bytes().size()))
                    continue;
                QVector<int> calibrationIndices;
                QVector<openj7::Calibration> bankCalibrations;
                for (int index = 0; index < visibleCalibrations_.size(); ++index) {
                    if (visibleCalibrations_.at(index).binarySegmentOffset != segmentOffset)
                        continue;
                    calibrationIndices.append(index);
                    bankCalibrations.append(visibleCalibrations_.at(index));
                }
                const QByteArray bankBytes = document_.bytes().mid(
                    static_cast<int>(segmentOffset), bankSize);
                openj7::CalibrationMapReader::resolveRuntimeAxes(
                    bankCalibrations, bankBytes);
                for (int index = 0; index < calibrationIndices.size(); ++index)
                    visibleCalibrations_[calibrationIndices.at(index)] =
                        bankCalibrations.at(index);
            }
        } else {
            openj7::CalibrationMapReader::resolveRuntimeAxes(
                visibleCalibrations_, document_.bytes());
        }
    }

    if (document_.isOpen() && dualBankImage_) {
        for (int bankIndex = 0; bankIndex < 2; ++bankIndex) {
            const quint64 segmentOffset = static_cast<quint64>(bankIndex) * 0x10000u;
            const QString rootLabel = QStringLiteral("OpenJ7 калибровки %1").arg(bankIndex + 1);
            const bool mapHasSecondIdentification = std::any_of(
                visibleCalibrations_.cbegin(), visibleCalibrations_.cend(),
                [&rootLabel](const openj7::Calibration &calibration) {
                    return calibration.rootLabel == rootLabel
                        && calibration.recordKind
                            == openj7::CalibrationRecordKind::Identification
                        && calibration.name == QStringLiteral("Идентификационные данные 2");
                });
            const int firstIdentityIndex = visibleCalibrations_.size();
            appendOpenJ7BinaryIdentification(visibleCalibrations_,
                document_.bytes().mid(static_cast<int>(segmentOffset), 0x10000));
            if (mapHasSecondIdentification
                && visibleCalibrations_.size() - firstIdentityIndex > 1)
                visibleCalibrations_.removeLast();
            for (int index = firstIdentityIndex; index < visibleCalibrations_.size(); ++index) {
                auto &calibration = visibleCalibrations_[index];
                calibration.rootLabel = rootLabel;
                calibration.binarySegmentOffset = segmentOffset;
            }
        }
    } else if (document_.isOpen()) {
        const bool mapHasSecondIdentification = std::any_of(
            visibleCalibrations_.cbegin(), visibleCalibrations_.cend(),
            [](const openj7::Calibration &calibration) {
                return calibration.recordKind == openj7::CalibrationRecordKind::Identification
                    && calibration.name == QStringLiteral("Идентификационные данные 2");
            });
        const int firstIdentityIndex = visibleCalibrations_.size();
        appendOpenJ7BinaryIdentification(visibleCalibrations_, document_.bytes());
        if (mapHasSecondIdentification
            && visibleCalibrations_.size() - firstIdentityIndex > 1)
            visibleCalibrations_.removeLast();
    }

    referencedCalibrationAddresses_.clear();
    calibrationUsageKnown_ = false;
    if (document_.isOpen()) {
        const auto usage = openj7::CalibrationUsageScanner::scan(document_.bytes());
        calibrationUsageKnown_ = usage.isOpenJ7Image;
        referencedCalibrationAddresses_ = usage.referencedAddresses;
    }
    tree_->clear();
    QHash<QString, QTreeWidgetItem *> folders;
    QHash<QString, QTreeWidgetItem *> roots;
    if (dualBankImage_) {
        for (int bankIndex = 0; bankIndex < 2; ++bankIndex) {
            const QString rootLabel = QStringLiteral("OpenJ7 калибровки %1")
                .arg(bankIndex + 1);
            auto *root = new QTreeWidgetItem(tree_, {rootLabel});
            root->setExpanded(false);
            roots.insert(rootLabel, root);
            folders.insert(rootLabel, root);
        }
    }

    for (int index = 0; index < visibleCalibrations_.size(); ++index) {
        const auto &calibration = visibleCalibrations_.at(index);
        QStringList path = calibration.path;
        if (path.isEmpty())
            path.append(QStringLiteral("Калибровки"));
        const QString rootLabel = calibration.rootLabel.isEmpty()
            ? QStringLiteral("OpenJ7 калибровки") : calibration.rootLabel;
        QTreeWidgetItem *root = roots.value(rootLabel, nullptr);
        if (!root) {
            root = new QTreeWidgetItem(tree_, {rootLabel});
            root->setExpanded(false);
            roots.insert(rootLabel, root);
            folders.insert(rootLabel, root);
        }
        QTreeWidgetItem *parent = root;
        QString key = rootLabel;
        for (const QString &component : path) {
            key += QLatin1Char('/') + component;
            if (!folders.contains(key)) {
                auto *folder = new QTreeWidgetItem(parent, {component});
                folder->setExpanded(false);
                folders.insert(key, folder);
            }
            parent = folders.value(key);
        }

        const QString label = calibration.name.isEmpty()
            ? calibration.identifier : calibration.name;
        auto *item = new QTreeWidgetItem(parent, {label});
        item->setIcon(0, calibrationIcon(calibration));
        item->setData(0, kCalibrationIndexRole, index);
        if (calibration.recordKind == openj7::CalibrationRecordKind::Flags) {
            item->setToolTip(0, QStringLiteral("Страница флагов, байтов данных: %1")
                             .arg(calibration.rows / 8));
        } else if (calibration.recordKind == openj7::CalibrationRecordKind::Identification) {
            item->setToolTip(0, QStringLiteral("Идентификационная страница, полей: %1")
                             .arg(calibration.identificationFields.size()));
        } else {
            QString tooltip = QStringLiteral("Адрес 0x%1, тип %2, размер %3×%4")
                             .arg(QString::number(calibration.targetAddress, 16)
                                  .rightJustified(4, QLatin1Char('0')).toUpper())
                             .arg(storageName(calibration.storage))
                             .arg(calibration.rows)
                             .arg(calibration.columns);
            const quint32 imageAddress = openj7::binaryImageAddress(
                calibration.targetAddress);
            if (calibrationUsageKnown_ && imageAddress <= 0xFFFFu
                && !referencedCalibrationAddresses_.contains(
                    static_cast<quint16>(imageAddress)))
                tooltip += QStringLiteral("\nКалибровка не используется в данном ПО");
            item->setToolTip(0, tooltip);
        }
    }
    tree_->collapseAll();
    table_->clear();
    table_->setRowCount(0);
    table_->setColumnCount(0);
    details_->setText(QStringLiteral("Выберите калибровку в дереве."));
}

quint64 MainWindow::cellOffset(const openj7::Calibration &calibration, int index) const
{
    const quint64 stride = calibration.storage == openj7::StorageKind::UInt16Separated
        ? 1u : static_cast<quint64>(calibration.elementWidth);
    const quint64 address = static_cast<quint64>(
        openj7::binaryImageAddress(calibration.targetAddress))
        + static_cast<quint64>(index) * stride;
    const quint64 base = static_cast<quint64>(binaryBase_->value());
    return address >= base
        ? calibration.binarySegmentOffset + address - base
        : std::numeric_limits<quint64>::max();
}

void MainWindow::showCalibration(QTreeWidgetItem *item)
{
    table_->clear();
    table_->setRowCount(0);
    table_->setColumnCount(0);
    flagsTable_->setRowCount(0);
    identificationTable_->setRowCount(0);
    plot_->hide();
    table_->hide();
    plotControls_->hide();
    mapViewBar_->hide();
    mapEditScrollArea_->hide();
    mapEditBar_->hide();
    activeCalibrationEditable_ = false;
    selectedPointIndices_.clear();
    plot_->setSelectedIndices({});
    selectionSyncing_ = true;
    table_->clearSelection();
    selectionSyncing_ = false;
    scalarValueAvailable_ = false;
    scalarElementIndex_ = -1;
    if (!item || !item->data(0, kCalibrationIndexRole).isValid()) {
        activeCalibrationIndex_ = -1;
        details_->setText(QStringLiteral("Выберите калибровку в дереве."));
        viewStack_->setCurrentIndex(kTablePage);
        updateCommandActions();
        return;
    }
    const int index = item->data(0, kCalibrationIndexRole).toInt();
    if (index < 0 || index >= visibleCalibrations_.size()) {
        activeCalibrationIndex_ = -1;
        return;
    }
    activeCalibrationIndex_ = index;
    syncComparisonSelectionToActiveCalibration();
    updateCommandActions();
    const auto &calibration = visibleCalibrations_.at(index);
    const bool hashMatches = binaryMatchesA2l(calibration);
    const bool isIdentification = calibration.recordKind
        == openj7::CalibrationRecordKind::Identification;
    const bool canEdit = document_.isOpen()
        && (calibration.valuesEditable || isIdentification)
        && (!calibration.hasA2lType || hashMatches);

    if (calibration.recordKind == openj7::CalibrationRecordKind::Flags) {
        details_->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
        details_->setText(QStringLiteral("%1\nСтраница флагов · активных байтов: %2")
                              .arg(calibration.name)
                              .arg(calibration.rows / 8));
    } else if (calibration.recordKind == openj7::CalibrationRecordKind::Identification) {
        details_->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);
        const QString description = calibration.identificationDescription.isEmpty()
            ? QStringLiteral("Идентификационные поля из карты")
            : calibration.identificationDescription;
        details_->setText(QStringLiteral("%1\n%2")
                              .arg(calibration.name, description));
    }
    else
        details_->setText(QStringLiteral("%1\nАдрес: 0x%2 · Размер: %3 × %4 · Тип: %5%6")
            .arg(calibration.name)
            .arg(QString::number(calibration.targetAddress, 16)
                 .rightJustified(4, QLatin1Char('0')).toUpper())
            .arg(calibration.rows)
            .arg(calibration.columns)
            .arg(storageName(calibration.storage))
            .arg(calibration.hasA2lType ? QStringLiteral(" · тип взят из A2L")
                                        : QStringLiteral(" · тип взят из .j7")));
    const quint32 imageAddress = openj7::binaryImageAddress(calibration.targetAddress);
    if (imageAddress != calibration.targetAddress)
        details_->setText(details_->text()
            + QStringLiteral("\nСмещение в BIN: 0x%1")
                .arg(imageAddress, 4, 16, QLatin1Char('0')).toUpper());

    if (calibration.recordKind == openj7::CalibrationRecordKind::Numeric
        && calibrationUsageKnown_
        && openj7::binaryImageAddress(calibration.targetAddress) <= 0xFFFFu
        && !referencedCalibrationAddresses_.contains(
            static_cast<quint16>(openj7::binaryImageAddress(calibration.targetAddress)))
        && !editAnywayCalibrationAddresses_.contains(
            calibration.binarySegmentOffset
                + openj7::binaryImageAddress(calibration.targetAddress))) {
        viewStack_->setCurrentIndex(kUnusedCalibrationPage);
        return;
    }

    if (calibration.recordKind == openj7::CalibrationRecordKind::Flags) {
        viewStack_->setCurrentIndex(kFlagsPage);
        if (!document_.isOpen()) {
            details_->setText(details_->text()
                + QStringLiteral("\nОткройте BIN, чтобы прочитать состояния флагов."));
            return;
        }

        QSignalBlocker blocker(flagsTable_);
        for (int slot = 0; slot < calibration.flagAddresses.size(); ++slot) {
            const quint32 address = calibration.flagAddresses.at(slot);
            if (address == 0 || address == 0xFFFFFFFFu)
                continue;
            const quint32 imageAddress = openj7::binaryImageAddress(address);
            const quint64 base = static_cast<quint64>(binaryBase_->value());
            const quint64 offset = imageAddress >= base ? imageAddress - base
                                                   : std::numeric_limits<quint64>::max();
            const quint64 bankOffset = offset == std::numeric_limits<quint64>::max()
                ? offset : calibration.binarySegmentOffset + offset;
            for (int bit = 0; bit < 8; ++bit) {
                const int labelIndex = slot * 8 + bit;
                const QString label = labelIndex < calibration.flagLabels.size()
                    ? calibration.flagLabels.at(labelIndex).trimmed() : QString();
                if (label.isEmpty())
                    continue;

                qint64 byteValue = 0;
                quint16 raw = 0;
                QString error;
                const bool readOk = document_.readCell(bankOffset, 1,
                                                       openj7::StorageKind::UInt8,
                                                       &byteValue, &raw, &error);
                const int row = flagsTable_->rowCount();
                flagsTable_->insertRow(row);
                auto *flagItem = new QTableWidgetItem(label);
                flagItem->setFlags((flagItem->flags() & ~Qt::ItemIsEditable)
                                   | Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
                flagItem->setCheckState(readOk && (byteValue & (1 << bit))
                                            ? Qt::Checked : Qt::Unchecked);
                flagItem->setData(kFlagAddressRole, address);
                flagItem->setData(kFlagBitRole, bit);
                flagItem->setToolTip(QStringLiteral("BIN 0x%1, бит %2")
                                         .arg(address, 4, 16, QLatin1Char('0'))
                                         .arg(bit).toUpper());
                if (!canEdit || !readOk)
                    flagItem->setFlags(flagItem->flags() & ~Qt::ItemIsUserCheckable);
                if (!readOk)
                    flagItem->setToolTip(error);
                flagsTable_->setItem(row, 0, flagItem);
            }
        }
        flagsTable_->resizeRowsToContents();
        return;
    }

    if (calibration.recordKind == openj7::CalibrationRecordKind::Identification) {
        viewStack_->setCurrentIndex(kIdentificationPage);
        QSignalBlocker blocker(identificationTable_);
        int row = 0;
        const quint64 base = static_cast<quint64>(binaryBase_->value());
        bool hasEditableField = false;
        for (const auto &field : calibration.identificationFields) {
            identificationTable_->insertRow(row);
            auto *nameItem = new QTableWidgetItem(field.name);
            nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsEditable);
            identificationTable_->setItem(row, 0, nameItem);

            quint32 address = 0;
            const bool addressResolved = resolvedIdentityAddress(field, &address);
            quint64 offset = std::numeric_limits<quint64>::max();
            if (addressResolved && address >= base)
                offset = calibration.binarySegmentOffset + address - base;
            if (addressResolved)
                nameItem->setToolTip(QStringLiteral("BIN 0x%1")
                                         .arg(address, 4, 16, QLatin1Char('0')).toUpper());

            QString valueText;
            bool valueAvailable = false;
            if (document_.isOpen() && addressResolved
                && offset <= static_cast<quint64>(document_.bytes().size())
                && static_cast<quint64>(field.length)
                    <= static_cast<quint64>(document_.bytes().size()) - offset) {
                const QByteArray raw = document_.bytes().mid(static_cast<int>(offset), field.length);
                QTextCodec *codec = QTextCodec::codecForName("Windows-1251");
                valueText = codec ? codec->toUnicode(raw) : QString::fromLatin1(raw);
                valueText.remove(QChar::Null);
                valueText = valueText.trimmed();
                valueAvailable = true;
            }
            auto *valueEdit = new QLineEdit(identificationTable_);
            valueEdit->setFrame(true);
            valueEdit->setText(valueText);
            valueEdit->setProperty("lastAcceptedText", valueText);
            valueEdit->setMaxLength(qMax(0, field.length));
            if (!addressResolved)
                valueEdit->setToolTip(QStringLiteral(
                    "Относительный адрес из .j7 не сопоставлен с подтверждённым полем BIN."));
            const bool fieldEditable = canEdit && addressResolved && valueAvailable;
            hasEditableField = hasEditableField || fieldEditable;
            valueEdit->setEnabled(fieldEditable);
            if (fieldEditable) {
                connect(valueEdit, &QLineEdit::editingFinished, this,
                        [this, valueEdit, address, length = field.length,
                         segmentOffset = calibration.binarySegmentOffset] {
                            onIdentityValueChanged(valueEdit, address, length, segmentOffset);
                        });
            }
            identificationTable_->setCellWidget(row++, 1, valueEdit);
        }
        if (row == 0) {
            identificationTable_->insertRow(0);
            identificationTable_->setItem(0, 0,
                new QTableWidgetItem(QStringLiteral("Нет описанных полей")));
        }
        identificationTable_->resizeRowsToContents();
        if (!document_.isOpen()) {
            details_->setText(details_->text()
                + QStringLiteral("\nОткройте BIN, чтобы связать описание с образом."));
        } else if (!hasEditableField) {
            details_->setText(details_->text()
                + QStringLiteral("\nВ карте нет подтверждённых адресов полей BIN."));
        }
        return;
    }

    if (!document_.isOpen()) {
        details_->setText(details_->text() + QStringLiteral("\nОткройте BIN, чтобы увидеть значения."));
        viewStack_->setCurrentIndex(kTablePage);
        return;
    }
    if (calibration.hasA2lType && !hashMatches) {
        details_->setText(details_->text()
            + QStringLiteral("\nSHA-256 BIN не совпадает с A2L; редактирование заблокировано."));
    }
    if (calibration.storage == openj7::StorageKind::UInt16Separated) {
        details_->setText(details_->text()
            + QStringLiteral("\nРаздельное хранение: младший байт в основной плоскости, старший — по адресу +0x100."));
    }
    if (calibration.rows > 1 || calibration.columns > 1) {
        details_->setText(details_->text()
            + (calibration.hasUsableValueConversion()
                ? QStringLiteral("\nТаблица и график показывают физические значения; BIN хранит кодированные точки.")
                : QStringLiteral("\nКарта не содержит конверсии значений; показаны коды BIN.")));
    }

    const int rows = qBound(1, calibration.rows, 255);
    const int columns = qBound(1, calibration.columns, 255);
    const bool knownStorage = calibration.storage != openj7::StorageKind::Unknown
        && calibration.elementWidth > 0;
    activeCalibrationEditable_ = canEdit && knownStorage;
    updateCommandActions();
    QVector<qint64> values;
    values.reserve(rows * columns);
    QVector<bool> readable;
    readable.reserve(rows * columns);
    for (int cellIndex = 0; cellIndex < rows * columns; ++cellIndex) {
        const quint64 offset = cellOffset(calibration, cellIndex);
        qint64 value = 0;
        quint16 raw = 0;
        QString error;
        const bool readOk = knownStorage
            && document_.readCell(offset, calibration.elementWidth,
                                  calibration.storage, &value, &raw, &error);
        values.append(readOk ? value : 0);
        readable.append(readOk);
    }

    if (rows == 1 && columns == 1) {
        viewStack_->setCurrentIndex(kScalarPage);
        if (!readable.value(0)) {
            details_->setText(details_->text() + QStringLiteral("\nНе удалось прочитать значение."));
            scalarCurrent_->setEnabled(false);
            scalarValueAvailable_ = false;
            return;
        }
        const qint64 minimum = storageMinimum(calibration.storage, calibration.elementWidth);
        const qint64 maximum = storageMaximum(calibration.storage, calibration.elementWidth);
        const qint64 value = values.first();
        scalarValueAvailable_ = false;
        scalarElementIndex_ = 0;
        scalarLastValue_ = value;
        scalarMinimum_->setText(QString::number(minimum));
        scalarMaximum_->setText(QString::number(maximum));
        scalarPrevious_->setText(QString::number(value));
        const QSignalBlocker scalarBlocker(scalarCurrent_);
        scalarCurrent_->setRange(static_cast<int>(minimum), static_cast<int>(maximum));
        scalarProgress_->setRange(static_cast<int>(minimum), static_cast<int>(maximum));
        scalarProgress_->setValue(static_cast<int>(value));
        scalarProgress_->setEnabled(canEdit);
        scalarCurrent_->setEnabled(canEdit);
        scalarCurrent_->setValue(static_cast<int>(value));
        scalarValueAvailable_ = true;
        return;
    }

    QVector<double> displayValues;
    displayValues.reserve(values.size());
    for (const qint64 raw : values)
        displayValues.append(calibrationDisplayValue(calibration, raw));
    const auto displayRange = calibrationDisplayRange(calibration);

    viewStack_->setCurrentIndex(kTablePage);
    const bool showPlot = rows > 1 || columns > 1;
    if (showPlot) {
        mapViewBar_->show();
        const bool hasSlices = rows > 1 && columns > 1;
        plotViewButton_->setText(hasSlices ? QStringLiteral("Поверхность")
                                           : QStringLiteral("График"));
        const QSignalBlocker sliderBlocker(sliceSlider_);
        sliceSlider_->setRange(0, hasSlices ? rows - 1 : 0);
        sliceSlider_->setValue(0);
        sliceLabel_->setText(QStringLiteral("Срез: 0"));
        sliceSlider_->setVisible(hasSlices);
        sliceLabel_->setVisible(hasSlices);
        plot3dCheck_->setVisible(hasSlices);
        plot3dCheck_->setChecked(true);
        plot_->setThreeDimensional(true);
        plot_->setSliceIndex(0);
        {
            const QSignalBlocker comparisonSliderBlocker(comparisonSliceSlider_);
            comparisonSliceSlider_->setValue(qBound(
                comparisonSliceSlider_->minimum(), 0,
                comparisonSliceSlider_->maximum()));
        }
        comparisonSliceLabel_->setText(
            QStringLiteral("Срез: %1").arg(comparisonSliceSlider_->value()));
        comparisonPlot_->setThreeDimensional(true);
        comparisonPlot_->setSliceIndex(comparisonSliceSlider_->value());
        plot_->setData(rows, columns, displayValues,
                       canEdit && (rows > 1 || columns > 1),
                       displayRange.first, displayRange.second,
                       [this](int valueIndex, double value) {
                           writeCalibrationValue(valueIndex, value);
                       }, calibration.xAxisLabel, calibration.yAxisLabel,
                       calibration.valueAxisLabel,
                       calibration.xAxisValues, calibration.yAxisValues);
        plot_->setSelectedIndices(selectedPointIndices_);
    }
    table_->setRowCount(rows);
    table_->setColumnCount(columns);
    for (int column = 0; column < columns; ++column) {
        auto *header = new QTableWidgetItem(axisCellText(
            calibration.xAxisValues, column, columns));
        if (!calibration.xAxisLabel.isEmpty())
            header->setToolTip(calibration.xAxisValues.size() == columns
                ? calibration.xAxisLabel
                : calibration.xAxisLabel
                    + QStringLiteral(" · физические координаты не заданы"));
        table_->setHorizontalHeaderItem(column, header);
    }
    for (int row = 0; row < rows; ++row) {
        auto *header = new QTableWidgetItem(axisCellText(
            calibration.yAxisValues, row, rows));
        if (!calibration.yAxisLabel.isEmpty())
            header->setToolTip(calibration.yAxisValues.size() == rows
                ? calibration.yAxisLabel
                : calibration.yAxisLabel
                    + QStringLiteral(" · физические координаты не заданы"));
        table_->setVerticalHeaderItem(row, header);
    }

    const auto displayBounds = displayValues.isEmpty()
        ? std::pair<double, double>{0.0, 0.0}
        : std::pair<double, double>{
            *std::min_element(displayValues.cbegin(), displayValues.cend()),
            *std::max_element(displayValues.cbegin(), displayValues.cend())};
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            const int cellIndex = row * columns + column;
            const quint64 offset = cellOffset(calibration, cellIndex);
            const double value = displayValues.value(cellIndex);
            const bool readOk = readable.value(cellIndex);
            QString error;
            quint16 ignoredRaw = 0;
            if (!readOk && knownStorage)
                document_.readCell(offset, calibration.elementWidth, calibration.storage,
                                   nullptr, &ignoredRaw, &error);
            QString text;
            if (!knownStorage) {
                text = QStringLiteral("—");
            } else if (!readOk) {
                text = QStringLiteral("!");
            } else {
                text = QString::number(value, 'g', 8);
            }

            auto *cell = new QTableWidgetItem(text);
            cell->setTextAlignment(Qt::AlignCenter);
            cell->setData(kCellOffsetRole, QVariant::fromValue<qulonglong>(offset));
            cell->setData(kCellWidthRole, calibration.elementWidth);
            cell->setData(kCellStorageRole, static_cast<int>(calibration.storage));
            cell->setData(kCellPreviousTextRole, text);
            if (!canEdit || !readOk)
                cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
            if (readOk && rows > 1) {
                cell->setBackground(calibrationColor(value, displayBounds.first,
                                                     displayBounds.second));
            }
            if (!readOk && !error.isEmpty())
                cell->setToolTip(error);
            table_->setItem(row, column, cell);
        }
    }
    mapEditBar_->setVisible(showPlot);
    mapEditScrollArea_->setVisible(showPlot);
    if (knownStorage) {
        setValueSpin_->setRange(displayRange.first, displayRange.second);
        setValueSpin_->setValue(displayValues.value(0));
    }
    updateEditControls();
    if (showPlot)
        setMapView(true);
}

void MainWindow::onCellChanged(QTableWidgetItem *item)
{
    if (!item || !item->flags().testFlag(Qt::ItemIsEditable))
        return;

    if (activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;

    const auto storage = static_cast<openj7::StorageKind>(
        item->data(kCellStorageRole).toInt());
    const int width = item->data(kCellWidthRole).toInt();
    const quint64 offset = item->data(kCellOffsetRole).toULongLong();
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    double displayedValue = 0.0;
    qint64 rawValue = 0;
    QString error;
    const bool parsed = parseDisplayNumber(item->text(), &displayedValue)
        && calibrationRawValue(calibration, displayedValue, &rawValue, &error);

    const ByteSnapshot before = parsed
        ? captureBytes(physicalCellOffsets(offset, width, storage)) : ByteSnapshot{};
    if (!parsed || !document_.writeCell(offset, width, storage, rawValue, &error)) {
        if (error.isEmpty())
            error = QStringLiteral("Введите корректное числовое значение.");
        const QSignalBlocker blocker(table_);
        item->setText(item->data(kCellPreviousTextRole).toString());
        QMessageBox::warning(this, QStringLiteral("Некорректное значение"), error);
        return;
    }

    const QString acceptedText = QString::number(
        calibrationDisplayValue(calibration, rawValue), 'g', 8);
    {
        const QSignalBlocker blocker(table_);
        item->setText(acceptedText);
        item->setData(kCellPreviousTextRole, acceptedText);
    }
    recordByteChanges(before);
    refreshPlot();
    updateStatus();
    updateWindowTitle();
}

void MainWindow::onFlagCellChanged(QTableWidgetItem *item)
{
    if (!item || item->column() != 0 || !document_.isOpen()
        || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const quint64 address = openj7::binaryImageAddress(
        static_cast<quint32>(item->data(kFlagAddressRole).toULongLong()));
    const int bit = item->data(kFlagBitRole).toInt();
    const quint64 base = static_cast<quint64>(binaryBase_->value());
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    if (bit < 0 || bit > 7 || address < base)
        return;

    const quint64 offset = calibration.binarySegmentOffset + address - base;
    qint64 byteValue = 0;
    quint16 raw = 0;
    QString error;
    if (!document_.readCell(offset, 1, openj7::StorageKind::UInt8,
                            &byteValue, &raw, &error)) {
        QMessageBox::warning(this, QStringLiteral("Флаг не прочитан"), error);
        showCalibration(tree_->currentItem());
        return;
    }

    const qint64 mask = static_cast<qint64>(1u << bit);
    const qint64 updated = item->checkState() == Qt::Checked
        ? byteValue | mask : byteValue & ~mask;
    const ByteSnapshot before = captureBytes({offset});
    if (!document_.writeCell(offset, 1, openj7::StorageKind::UInt8, updated, &error)) {
        QMessageBox::warning(this, QStringLiteral("Флаг не записан"), error);
        showCalibration(tree_->currentItem());
        return;
    }
    recordByteChanges(before);
    updateStatus();
    updateWindowTitle();
}

void MainWindow::onIdentityValueChanged(QLineEdit *value, quint64 address, int length,
                                        quint64 binarySegmentOffset)
{
    if (!value || !value->isEnabled() || !document_.isOpen())
        return;
    const quint64 base = static_cast<quint64>(binaryBase_->value());
    const QString entered = value->text();
    const QString previous = value->property("lastAcceptedText").toString();
    if (entered == previous)
        return;

    QTextCodec *codec = QTextCodec::codecForName("Windows-1251");
    const QByteArray encoded = codec ? codec->fromUnicode(entered) : entered.toLatin1();
    QString error;
    const quint64 offset = address >= base
        ? binarySegmentOffset + address - base : std::numeric_limits<quint64>::max();
    const bool addressValid = address >= base
        && offset <= static_cast<quint64>(document_.bytes().size())
        && length >= 0
        && static_cast<quint64>(length)
            <= static_cast<quint64>(document_.bytes().size()) - offset;
    const bool encodingValid = !codec || codec->toUnicode(encoded) == entered;
    if (!addressValid || length <= 0 || encoded.size() > length || !encodingValid) {
        error = QStringLiteral("Значение не помещается в поле длиной %1 байт или содержит неподдерживаемые символы.")
                    .arg(length);
    } else {
        QVector<quint64> offsets;
        offsets.reserve(length);
        for (int index = 0; index < length; ++index)
            offsets.append(offset + static_cast<quint64>(index));
        const ByteSnapshot before = captureBytes(std::move(offsets));
        for (int index = 0; index < length; ++index) {
            const quint8 byte = index < encoded.size()
                ? static_cast<quint8>(encoded.at(index)) : static_cast<quint8>(' ');
            if (!document_.writeCell(offset + static_cast<quint64>(index), 1,
                                     openj7::StorageKind::UInt8, byte, &error))
                break;
        }
        if (error.isEmpty())
            recordByteChanges(before);
    }
    if (!error.isEmpty()) {
        value->setText(previous);
        QMessageBox::warning(this, QStringLiteral("Поле идентификации не записано"), error);
        return;
    }

    value->setProperty("lastAcceptedText", entered);
    updateStatus();
    updateWindowTitle();
}

void MainWindow::onScalarValueChanged(int value)
{
    if (!scalarValueAvailable_ || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const quint64 offset = cellOffset(calibration, scalarElementIndex_);
    const ByteSnapshot before = captureBytes(
        physicalCellOffsets(offset, calibration.elementWidth, calibration.storage));
    QString error;
    if (!document_.writeCell(offset, calibration.elementWidth, calibration.storage,
                             value, &error)) {
        QMessageBox::warning(this, QStringLiteral("Значение не записано"), error);
        const QSignalBlocker blocker(scalarCurrent_);
        scalarCurrent_->setValue(static_cast<int>(scalarLastValue_));
        scalarProgress_->setValue(static_cast<int>(scalarLastValue_));
        return;
    }
    recordByteChanges(before);
    scalarPrevious_->setText(QString::number(scalarLastValue_));
    scalarLastValue_ = value;
    scalarProgress_->setValue(value);
    updateStatus();
    updateWindowTitle();
}

void MainWindow::beginScalarScrub()
{
    if (!scalarValueAvailable_ || !scalarCurrent_->isEnabled()
        || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const quint64 offset = cellOffset(calibration, scalarElementIndex_);
    scalarScrubBefore_ = captureBytes(
        physicalCellOffsets(offset, calibration.elementWidth, calibration.storage));
    scalarScrubInitialValue_ = scalarCurrent_->value();
    scalarScrubActive_ = true;
}

void MainWindow::updateScalarScrub(int value)
{
    if (!scalarScrubActive_ || !scalarCurrent_->isEnabled()
        || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const quint64 offset = cellOffset(calibration, scalarElementIndex_);
    QString error;
    if (!document_.writeCell(offset, calibration.elementWidth, calibration.storage,
                             value, &error)) {
        scalarProgress_->setValue(scalarCurrent_->value());
        statusBar()->showMessage(error);
        return;
    }
    {
        const QSignalBlocker blocker(scalarCurrent_);
        scalarCurrent_->setValue(value);
    }
    scalarProgress_->setValue(value);
    updateStatus();
    updateWindowTitle();
}

void MainWindow::finishScalarScrub()
{
    if (!scalarScrubActive_)
        return;
    scalarScrubActive_ = false;
    const qint64 finalValue = scalarCurrent_->value();
    recordByteChanges(scalarScrubBefore_);
    if (finalValue != scalarScrubInitialValue_) {
        scalarPrevious_->setText(QString::number(scalarScrubInitialValue_));
        scalarLastValue_ = finalValue;
    }
    scalarScrubBefore_.clear();
    updateStatus();
    updateWindowTitle();
}

void MainWindow::setMapView(bool showPlot)
{
    if (!mapViewBar_)
        return;
    {
        const QSignalBlocker blocker(plotViewButton_);
        plotViewButton_->setChecked(showPlot);
    }
    {
        const QSignalBlocker blocker(tableViewButton_);
        tableViewButton_->setChecked(!showPlot);
    }
    plot_->setVisible(showPlot);
    table_->setVisible(!showPlot);
    plotControls_->setVisible(showPlot && sliceSlider_->maximum() > 0);
    setComparisonMapView(showPlot);
}

void MainWindow::setComparisonMapView(bool showPlot)
{
    if (!comparisonMapViewBar_ || comparisonCalibrationIndex_ < 0
        || comparisonCalibrationIndex_ >= comparisonCalibrations_.size())
        return;
    const auto &calibration = comparisonCalibrations_.at(comparisonCalibrationIndex_);
    if (calibration.recordKind != openj7::CalibrationRecordKind::Numeric
        || (calibration.rows <= 1 && calibration.columns <= 1))
        return;

    {
        const QSignalBlocker blocker(comparisonPlotViewButton_);
        comparisonPlotViewButton_->setChecked(showPlot);
    }
    {
        const QSignalBlocker blocker(comparisonTableViewButton_);
        comparisonTableViewButton_->setChecked(!showPlot);
    }
    comparisonPlot_->setVisible(showPlot);
    comparisonTable_->setVisible(!showPlot);
    const bool hasSlices = calibration.rows > 1 && calibration.columns > 1;
    comparisonPlotControls_->setVisible(showPlot && hasSlices);
}

void MainWindow::writeCalibrationValue(int index, double value)
{
    writeCalibrationValues({qMakePair(index, value)});
}

MainWindow::ByteSnapshot MainWindow::captureBytes(QVector<quint64> offsets) const
{
    std::sort(offsets.begin(), offsets.end());
    offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());
    ByteSnapshot snapshot;
    snapshot.reserve(offsets.size());
    for (const quint64 offset : offsets) {
        if (offset < static_cast<quint64>(document_.bytes().size()))
            snapshot.append(qMakePair(offset,
                static_cast<quint8>(document_.bytes().at(static_cast<int>(offset)))));
    }
    return snapshot;
}

void MainWindow::recordByteChanges(const ByteSnapshot &before)
{
    QVector<ByteUndoChange> changes;
    changes.reserve(before.size());
    for (const auto &entry : before) {
        if (entry.first >= static_cast<quint64>(document_.bytes().size()))
            continue;
        const quint8 after = static_cast<quint8>(
            document_.bytes().at(static_cast<int>(entry.first)));
        if (entry.second != after)
            changes.append({entry.first, entry.second, after});
    }
    if (changes.isEmpty())
        return;

    undoStack_.push(new CallbackUndoCommand(
        QStringLiteral("Правка калибровки"),
        [this, changes = std::move(changes)](bool redo) {
            applyByteChanges(changes, redo);
        }));
}

void MainWindow::applyByteChanges(const QVector<ByteUndoChange> &changes, bool redo)
{
    QString error;
    for (const auto &change : changes) {
        const quint8 value = redo ? change.after : change.before;
        if (!document_.writeCell(change.offset, 1, openj7::StorageKind::UInt8,
                                 value, &error)) {
            QMessageBox::warning(this, QStringLiteral("Ошибка отмены"), error);
            return;
        }
    }
    refreshAfterUndo();
}

void MainWindow::refreshAfterUndo()
{
    if (tree_ && tree_->currentItem())
        showCalibration(tree_->currentItem());
    updateStatus();
    updateWindowTitle();
}

bool MainWindow::writeCalibrationValues(const QVector<QPair<int, double>> &changes)
{
    if (changes.isEmpty())
        return true;
    if (activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return false;

    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    QVector<QPair<int, qint64>> rawChanges;
    rawChanges.reserve(changes.size());
    for (const auto &change : changes) {
        qint64 raw = 0;
        QString error;
        if (!calibrationRawValue(calibration, change.second, &raw, &error)) {
            QMessageBox::warning(this, QStringLiteral("Значение вне диапазона"),
                error.isEmpty() ? QStringLiteral("Значение нельзя записать в BIN.")
                                : error);
            return false;
        }
        rawChanges.append(qMakePair(change.first, raw));
    }
    return writeCalibrationRawValues(rawChanges);
}

bool MainWindow::writeCalibrationRawValues(
    const QVector<QPair<int, qint64>> &changes)
{
    if (changes.isEmpty())
        return true;
    if (!document_.isOpen() || !activeCalibrationEditable_ || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return false;

    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const int cellCount = qBound(1, calibration.rows, 255)
        * qBound(1, calibration.columns, 255);
    const qint64 minimum = storageMinimum(calibration.storage, calibration.elementWidth);
    const qint64 maximum = storageMaximum(calibration.storage, calibration.elementWidth);
    QSet<int> seen;
    for (const auto &change : changes) {
        if (change.first < 0 || change.first >= cellCount || seen.contains(change.first)
            || change.second < minimum || change.second > maximum)
            return false;
        seen.insert(change.first);
    }

    QVector<quint64> byteOffsets;
    for (const auto &change : changes) {
        const quint64 offset = cellOffset(calibration, change.first);
        byteOffsets += physicalCellOffsets(offset, calibration.elementWidth,
                                           calibration.storage);
    }
    const ByteSnapshot before = captureBytes(std::move(byteOffsets));
    QString error;
    for (const auto &change : changes) {
        if (!document_.writeCell(cellOffset(calibration, change.first),
                                 calibration.elementWidth, calibration.storage,
                                 change.second, &error)) {
            QMessageBox::warning(this, QStringLiteral("Ячейка не записана"), error);
            return false;
        }
    }

    {
        const QSignalBlocker blocker(table_);
        for (const auto &change : changes) {
            const int row = change.first / qMax(1, calibration.columns);
            const int column = change.first % qMax(1, calibration.columns);
            if (auto *cell = table_->item(row, column)) {
                const QString text = QString::number(
                    calibrationDisplayValue(calibration, change.second), 'g', 8);
                cell->setText(text);
                cell->setData(kCellPreviousTextRole, text);
            }
        }
    }
    recordByteChanges(before);
    refreshPlot();
    updateStatus();
    updateWindowTitle();
    return true;
}

void MainWindow::syncTableSelectionToPlot()
{
    if (selectionSyncing_)
        return;
    QVector<int> indices;
    for (const QModelIndex &index : table_->selectionModel()->selectedIndexes())
        indices.append(index.row() * table_->columnCount() + index.column());
    indices = expandEndpointSelection(std::move(indices));
    selectedPointIndices_ = indices;
    {
        selectionSyncing_ = true;
        QSignalBlocker blocker(table_->selectionModel());
        table_->clearSelection();
        for (const int index : selectedPointIndices_) {
            if (index < 0 || table_->columnCount() <= 0)
                continue;
            const int row = index / table_->columnCount();
            const int column = index % table_->columnCount();
            if (auto *cell = table_->item(row, column))
                cell->setSelected(true);
        }
        selectionSyncing_ = false;
    }
    plot_->setSelectedIndices(selectedPointIndices_);
    updateEditControls();
}

void MainWindow::syncPlotSelectionToTable(QVector<int> indices)
{
    if (selectionSyncing_)
        return;
    selectionSyncing_ = true;
    selectedPointIndices_ = expandEndpointSelection(std::move(indices));
    {
        QSignalBlocker blocker(table_->selectionModel());
        table_->clearSelection();
        for (const int index : selectedPointIndices_) {
            if (index < 0 || table_->columnCount() <= 0)
                continue;
            const int row = index / table_->columnCount();
            const int column = index % table_->columnCount();
            if (auto *cell = table_->item(row, column))
                cell->setSelected(true);
        }
    }
    selectionSyncing_ = false;
    plot_->setSelectedIndices(selectedPointIndices_);
    updateEditControls();
}

QVector<int> MainWindow::expandEndpointSelection(QVector<int> indices) const
{
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    if (indices.size() != 2 || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return indices;

    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const int columns = qBound(1, calibration.columns, 255);
    const int first = indices.first();
    const int last = indices.last();
    if (first < 0 || last >= qBound(1, calibration.rows, 255) * columns)
        return indices;
    const int firstRow = first / columns;
    const int firstColumn = first % columns;
    const int lastRow = last / columns;
    const int lastColumn = last % columns;
    QVector<int> line;
    if (firstRow == lastRow) {
        for (int column = firstColumn; column <= lastColumn; ++column)
            line.append(firstRow * columns + column);
    } else if (firstColumn == lastColumn) {
        for (int row = firstRow; row <= lastRow; ++row)
            line.append(row * columns + firstColumn);
    } else {
        int row = firstRow;
        int column = firstColumn;
        const int columnStep = firstColumn < lastColumn ? 1 : -1;
        const int rowStep = firstRow < lastRow ? 1 : -1;
        const int columnDistance = qAbs(lastColumn - firstColumn);
        const int rowDistance = -qAbs(lastRow - firstRow);
        int error = columnDistance + rowDistance;
        while (true) {
            line.append(row * columns + column);
            if (row == lastRow && column == lastColumn)
                break;
            const int doubledError = 2 * error;
            if (doubledError >= rowDistance) {
                error += rowDistance;
                column += columnStep;
            }
            if (doubledError <= columnDistance) {
                error += columnDistance;
                row += rowStep;
            }
        }
    }
    return line;
}

void MainWindow::updateEditControls()
{
    const bool enabled = activeCalibrationEditable_ && document_.isOpen();
    const bool hasSelection = !selectedPointIndices_.isEmpty();
    setValueButton_->setEnabled(enabled && hasSelection);
    setValueSpin_->setEnabled(enabled && hasSelection);
    changeValueButton_->setEnabled(enabled && hasSelection);
    changeAmountSpin_->setEnabled(enabled && hasSelection);
    changePercentCheck_->setEnabled(enabled && hasSelection);
    interpolateButton_->setEnabled(enabled && selectedPointIndices_.size() >= 2);
    risingInterpolationSlider_->setEnabled(enabled);
    fallingInterpolationSlider_->setEnabled(enabled);
    selectionInfo_->setText(QStringLiteral("Выбрано: %1").arg(selectedPointIndices_.size()));
}

void MainWindow::applyValueToSelection()
{
    QVector<QPair<int, double>> changes;
    changes.reserve(selectedPointIndices_.size());
    for (const int index : selectedPointIndices_)
        changes.append(qMakePair(index, setValueSpin_->value()));
    writeCalibrationValues(changes);
}

void MainWindow::changeSelectionValues()
{
    if (activeCalibrationIndex_ < 0 || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    QVector<QPair<int, double>> changes;
    changes.reserve(selectedPointIndices_.size());
    for (const int index : selectedPointIndices_) {
        qint64 oldRawValue = 0;
        QString error;
        if (!document_.readCell(cellOffset(calibration, index), calibration.elementWidth,
                                calibration.storage, &oldRawValue, nullptr, &error)) {
            QMessageBox::warning(this, QStringLiteral("Ячейка не прочитана"), error);
            return;
        }
        const double oldValue = calibrationDisplayValue(calibration, oldRawValue);
        const double amount = changeAmountSpin_->value();
        const double changed = changePercentCheck_->isChecked()
            ? oldValue * (1.0 + amount / 100.0) : oldValue + amount;
        changes.append(qMakePair(index, changed));
    }
    writeCalibrationValues(changes);
}

void MainWindow::interpolateSelection()
{
    if (selectedPointIndices_.size() < 2 || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;

    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const int columns = qBound(1, calibration.columns, 255);
    if (!indicesFormGridLine(selectedPointIndices_, columns)) {
        QMessageBox::information(this, QStringLiteral("Выберите линию"),
            QStringLiteral("Для интерполяции выберите точки только в одной строке или столбце."));
        return;
    }

    if (selectedPointIndices_.size() < 3)
        return;

    const int startIndex = selectedPointIndices_.first();
    const int endIndex = selectedPointIndices_.last();
    qint64 startRawValue = 0;
    qint64 endRawValue = 0;
    QString error;
    if (!document_.readCell(cellOffset(calibration, startIndex), calibration.elementWidth,
                            calibration.storage, &startRawValue, nullptr, &error)
        || !document_.readCell(cellOffset(calibration, endIndex), calibration.elementWidth,
                               calibration.storage, &endRawValue, nullptr, &error)) {
        QMessageBox::warning(this, QStringLiteral("Точки не прочитаны"), error);
        return;
    }

    const double startValue = calibrationDisplayValue(calibration, startRawValue);
    const double endValue = calibrationDisplayValue(calibration, endRawValue);
    const int coefficient = endValue >= startValue
        ? risingInterpolationSlider_->value() : fallingInterpolationSlider_->value();
    const double exponent = 100.0 / qMax(1, coefficient);
    QVector<QPair<int, double>> changes;
    changes.reserve(selectedPointIndices_.size() - 2);
    for (int position = 1; position < selectedPointIndices_.size() - 1; ++position) {
        const double fraction = position
            / static_cast<double>(selectedPointIndices_.size() - 1);
        const double shapedFraction = std::pow(fraction, exponent);
        const double value = startValue + (endValue - startValue) * shapedFraction;
        changes.append(qMakePair(selectedPointIndices_.at(position), value));
    }
    writeCalibrationValues(changes);
}

void MainWindow::editPlotPoint(int index, double oldValue)
{
    if (!activeCalibrationEditable_ || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Редактирование точки"));
    dialog.setMinimumWidth(280);
    auto *layout = new QFormLayout(&dialog);
    layout->addRow(QStringLiteral("Прежнее значение:"),
                   new QLabel(QString::number(oldValue, 'g', 8), &dialog));
    auto *newValue = new QDoubleSpinBox(&dialog);
    newValue->setDecimals(6);
    const auto displayRange = calibrationDisplayRange(calibration);
    newValue->setRange(displayRange.first, displayRange.second);
    newValue->setValue(oldValue);
    layout->addRow(QStringLiteral("Новое значение:"), newValue);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel,
                                         &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addRow(buttons);
    if (dialog.exec() == QDialog::Accepted)
        writeCalibrationValue(index, newValue->value());
}

void MainWindow::refreshPlot()
{
    if (activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    const int rows = qBound(1, calibration.rows, 255);
    const int columns = qBound(1, calibration.columns, 255);
    QVector<double> values;
    values.reserve(rows * columns);
    for (int index = 0; index < rows * columns; ++index) {
        qint64 rawValue = 0;
        QString error;
        document_.readCell(cellOffset(calibration, index), calibration.elementWidth,
                           calibration.storage, &rawValue, nullptr, &error);
        values.append(calibrationDisplayValue(calibration, rawValue));
    }
    const bool canEdit = document_.isOpen() && calibration.valuesEditable
        && (!calibration.hasA2lType || binaryMatchesA2l(calibration));
    const auto displayRange = calibrationDisplayRange(calibration);
    plot_->setData(rows, columns, values, canEdit && (rows > 1 || columns > 1),
                   displayRange.first, displayRange.second,
                   [this](int valueIndex, double value) {
                       writeCalibrationValue(valueIndex, value);
                   }, calibration.xAxisLabel, calibration.yAxisLabel,
                   calibration.valueAxisLabel,
                   calibration.xAxisValues, calibration.yAxisValues);
    plot_->setSelectedIndices(selectedPointIndices_);
    plot_->setThreeDimensional(plot3dCheck_->isChecked());
    plot_->setSliceIndex(sliceSlider_->value());
    if (rows > 1 && !values.isEmpty()) {
        const auto bounds = std::minmax_element(values.cbegin(), values.cend());
        const QSignalBlocker blocker(table_);
        for (int index = 0; index < values.size(); ++index) {
            if (auto *cell = table_->item(index / columns, index % columns))
                cell->setBackground(calibrationColor(values.at(index),
                                                     *bounds.first, *bounds.second));
        }
    }
}

void MainWindow::updateStatus()
{
    QStringList parts;
    if (document_.isOpen()) {
        parts.append(QStringLiteral("BIN: %1 байт").arg(document_.bytes().size()));
        if (document_.isDirty())
            parts.append(QStringLiteral("есть несохранённые правки"));
    } else {
        parts.append(QStringLiteral("BIN не открыт"));
    }
    parts.append(QStringLiteral("калибровок: %1").arg(visibleCalibrations_.size()));
    if (!mapWarnings_.isEmpty())
        parts.append(QStringLiteral("предупреждений карты: %1").arg(mapWarnings_.size()));
    const bool a2lMismatch = std::any_of(
        visibleCalibrations_.cbegin(), visibleCalibrations_.cend(),
        [this](const openj7::Calibration &calibration) {
            return calibration.hasA2lType && !binaryMatchesA2l(calibration);
        });
    if (document_.isOpen() && a2lMismatch)
        parts.append(QStringLiteral("BIN не совпадает с SHA-256 A2L"));
    statusBar()->showMessage(parts.join(QStringLiteral(" · ")));
}

void MainWindow::updateWindowTitle()
{
    QString title = QStringLiteral("OpenJ7 Studio");
    if (document_.isOpen())
        title += QStringLiteral(" — ") + QFileInfo(document_.path()).fileName();
    if (document_.isDirty())
        title += QStringLiteral(" *");
    setWindowTitle(title);
}
