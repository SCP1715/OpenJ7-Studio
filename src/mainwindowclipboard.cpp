#include "mainwindow.h"

#include "calibrationplotwidget.h"

#include <QApplication>
#include <QClipboard>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QPixmap>
#include <QRegularExpression>
#include <QSet>
#include <QStackedWidget>
#include <QStatusBar>

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace {

const QString kCalibrationPointsMime =
    QStringLiteral("application/x-openj7-calibration-points+json");

bool parseClipboardNumber(QString text, double *value)
{
    if (!value)
        return false;
    text = text.trimmed();
    text.replace(QLatin1Char(','), QLatin1Char('.'));
    bool ok = false;
    const double parsed = QLocale::c().toDouble(text, &ok);
    if (!ok || !std::isfinite(parsed))
        return false;
    *value = parsed;
    return true;
}

QVector<int> sortedUniqueIndices(QVector<int> indices)
{
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    return indices;
}

QString clipboardNumber(double value)
{
    return QString::number(value, 'g', 15);
}

} // namespace

void MainWindow::copyCalibrationToClipboard()
{
    if (auto *lineEdit = qobject_cast<QLineEdit *>(QApplication::focusWidget())) {
        lineEdit->copy();
        return;
    }
    if (!document_.isOpen() || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size()) {
        QMessageBox::information(this, QStringLiteral("Копирование"),
                                 QStringLiteral("Сначала выберите калибровку."));
        return;
    }

    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    if (calibration.recordKind != openj7::CalibrationRecordKind::Numeric) {
        QMessageBox::information(this, QStringLiteral("Копирование"),
            QStringLiteral("Копирование точек доступно для числовых калибровок."));
        return;
    }

    const int rows = qBound(1, calibration.rows, 255);
    const int columns = qBound(1, calibration.columns, 255);
    const int cellCount = rows * columns;
    QVector<int> indices = sortedUniqueIndices(selectedPointIndices_);
    const bool selectedPart = !indices.isEmpty();
    if (!selectedPart) {
        indices.resize(cellCount);
        std::iota(indices.begin(), indices.end(), 0);
    }

    QJsonArray points;
    QStringList textLines{QStringLiteral("Index\tX\tY\tValue")};
    for (const int index : indices) {
        if (index < 0 || index >= cellCount) {
            QMessageBox::warning(this, QStringLiteral("Копирование"),
                QStringLiteral("Выделение содержит точку за пределами калибровки."));
            return;
        }
        qint64 rawValue = 0;
        QString error;
        if (!document_.readCell(cellOffset(calibration, index),
                                calibration.elementWidth, calibration.storage,
                                &rawValue, nullptr, &error)) {
            QMessageBox::warning(this, QStringLiteral("Копирование"),
                error.isEmpty() ? QStringLiteral("Не удалось прочитать точку калибровки.")
                                : error);
            return;
        }

        const int row = index / columns;
        const int column = index % columns;
        double physicalValue = static_cast<double>(rawValue);
        calibration.rawToPhysical(static_cast<double>(rawValue), &physicalValue);
        const double x = calibration.xAxisValues.size() == columns
            ? calibration.xAxisValues.at(column) : static_cast<double>(column);
        const bool hasY = rows > 1;
        const double y = !hasY ? 0.0
            : calibration.yAxisValues.size() == rows
                ? calibration.yAxisValues.at(row) : static_cast<double>(row);

        QJsonObject point;
        point.insert(QStringLiteral("index"), index);
        point.insert(QStringLiteral("row"), row);
        point.insert(QStringLiteral("column"), column);
        point.insert(QStringLiteral("x"), x);
        point.insert(QStringLiteral("hasY"), hasY);
        if (hasY)
            point.insert(QStringLiteral("y"), y);
        point.insert(QStringLiteral("value"), physicalValue);
        points.append(point);
        textLines.append(QStringLiteral("%1\t%2\t%3\t%4")
            .arg(index + 1)
            .arg(clipboardNumber(x))
            .arg(hasY ? clipboardNumber(y) : QString())
            .arg(clipboardNumber(physicalValue)));
    }

    QJsonObject payload;
    payload.insert(QStringLiteral("format"), QStringLiteral("OpenJ7StudioCalibrationPoints"));
    payload.insert(QStringLiteral("version"), 1);
    payload.insert(QStringLiteral("calibration"), calibration.name);
    payload.insert(QStringLiteral("rows"), rows);
    payload.insert(QStringLiteral("columns"), columns);
    payload.insert(QStringLiteral("selectedPart"), selectedPart);
    payload.insert(QStringLiteral("points"), points);

    auto *mime = new QMimeData;
    mime->setData(kCalibrationPointsMime,
                  QJsonDocument(payload).toJson(QJsonDocument::Compact));
    mime->setText(textLines.join(QLatin1Char('\n')));
    QApplication::clipboard()->setMimeData(mime);
    statusBar()->showMessage(QStringLiteral("Скопировано точек: %1").arg(indices.size()), 3000);
}

void MainWindow::pasteCalibrationFromClipboard()
{
    if (auto *lineEdit = qobject_cast<QLineEdit *>(QApplication::focusWidget())) {
        lineEdit->paste();
        return;
    }
    if (!document_.isOpen() || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size()) {
        QMessageBox::information(this, QStringLiteral("Вставка"),
                                 QStringLiteral("Сначала выберите целевую калибровку."));
        return;
    }

    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    if (calibration.recordKind != openj7::CalibrationRecordKind::Numeric
        || !activeCalibrationEditable_) {
        QMessageBox::warning(this, QStringLiteral("Вставка"),
            QStringLiteral("Выбранная калибровка недоступна для вставки точек."));
        return;
    }

    const int rows = qBound(1, calibration.rows, 255);
    const int columns = qBound(1, calibration.columns, 255);
    const int cellCount = rows * columns;
    const QVector<int> destinationSelection = sortedUniqueIndices(selectedPointIndices_);
    const QMimeData *mime = QApplication::clipboard()->mimeData();
    if (!mime) {
        QMessageBox::information(this, QStringLiteral("Вставка"),
                                 QStringLiteral("Буфер обмена пуст."));
        return;
    }

    QVector<QPair<int, double>> points;
    bool sourceSelectedPart = false;
    int sourceRows = 0;
    int sourceColumns = 0;
    bool pointSet = false;
    if (mime->hasFormat(kCalibrationPointsMime)) {
        QJsonParseError parseError;
        const QJsonDocument json = QJsonDocument::fromJson(
            mime->data(kCalibrationPointsMime), &parseError);
        if (parseError.error != QJsonParseError::NoError || !json.isObject()) {
            QMessageBox::warning(this, QStringLiteral("Вставка"),
                                 QStringLiteral("Буфер содержит повреждённые точки."));
            return;
        }
        const QJsonObject payload = json.object();
        if (payload.value(QStringLiteral("format")).toString()
                != QStringLiteral("OpenJ7StudioCalibrationPoints")
            || payload.value(QStringLiteral("version")).toInt() != 1) {
            QMessageBox::warning(this, QStringLiteral("Вставка"),
                                 QStringLiteral("Формат точек буфера не поддерживается."));
            return;
        }
        sourceRows = payload.value(QStringLiteral("rows")).toInt();
        sourceColumns = payload.value(QStringLiteral("columns")).toInt();
        sourceSelectedPart = payload.value(QStringLiteral("selectedPart")).toBool();
        const QJsonArray sourcePoints = payload.value(QStringLiteral("points")).toArray();
        if (sourceRows < 1 || sourceRows > 255 || sourceColumns < 1
            || sourceColumns > 255 || sourcePoints.isEmpty()) {
            QMessageBox::warning(this, QStringLiteral("Вставка"),
                                 QStringLiteral("Буфер не содержит пригодных точек."));
            return;
        }
        QSet<int> seen;
        for (const QJsonValue &entry : sourcePoints) {
            if (!entry.isObject()) {
                QMessageBox::warning(this, QStringLiteral("Вставка"),
                                     QStringLiteral("Буфер содержит точку неверного формата."));
                return;
            }
            const QJsonObject point = entry.toObject();
            const int index = point.value(QStringLiteral("index")).toInt(-1);
            const double value = point.value(QStringLiteral("value")).toDouble(
                std::numeric_limits<double>::quiet_NaN());
            if (index < 0 || index >= sourceRows * sourceColumns || seen.contains(index)
                || !std::isfinite(value)) {
                QMessageBox::warning(this, QStringLiteral("Вставка"),
                                     QStringLiteral("Буфер содержит недопустимую точку."));
                return;
            }
            seen.insert(index);
            points.append(qMakePair(index, value));
        }
        std::sort(points.begin(), points.end(), [](const auto &left, const auto &right) {
            return left.first < right.first;
        });
        pointSet = true;
    } else if (mime->hasText()) {
        const QStringList lines = mime->text().split(
            QRegularExpression(QStringLiteral("\\r?\\n")), Qt::SkipEmptyParts);
        if (lines.isEmpty()) {
            QMessageBox::information(this, QStringLiteral("Вставка"),
                                     QStringLiteral("Буфер обмена пуст."));
            return;
        }
        const QStringList header = lines.first().split(QLatin1Char('\t'));
        int indexColumn = -1;
        int valueColumn = -1;
        for (int column = 0; column < header.size(); ++column) {
            const QString name = header.at(column).trimmed().toLower();
            if (name == QStringLiteral("index"))
                indexColumn = column;
            else if (name == QStringLiteral("value"))
                valueColumn = column;
        }

        if (indexColumn >= 0 && valueColumn >= 0) {
            sourceSelectedPart = true;
            for (int line = 1; line < lines.size(); ++line) {
                const QStringList fields = lines.at(line).split(QLatin1Char('\t'));
                if (qMax(indexColumn, valueColumn) >= fields.size()) {
                    QMessageBox::warning(this, QStringLiteral("Вставка"),
                        QStringLiteral("Строка %1 не содержит индекс и значение.").arg(line + 1));
                    return;
                }
                bool indexOk = false;
                const int index = fields.at(indexColumn).trimmed().toInt(&indexOk) - 1;
                double value = 0.0;
                if (!indexOk || index < 0 || !parseClipboardNumber(
                        fields.at(valueColumn), &value)) {
                    QMessageBox::warning(this, QStringLiteral("Вставка"),
                        QStringLiteral("Не удалось прочитать точки в строке %1.").arg(line + 1));
                    return;
                }
                points.append(qMakePair(index, value));
            }
            pointSet = true;
        } else {
            QVector<QVector<double>> matrix;
            matrix.reserve(lines.size());
            for (int line = 0; line < lines.size(); ++line) {
                const QStringList fields = lines.at(line).split(QLatin1Char('\t'));
                QVector<double> rowValues;
                rowValues.reserve(fields.size());
                for (const QString &field : fields) {
                    double value = 0.0;
                    if (!parseClipboardNumber(field, &value)) {
                        QMessageBox::warning(this, QStringLiteral("Вставка"),
                            QStringLiteral("Не удалось прочитать число в строке %1.")
                                .arg(line + 1));
                        return;
                    }
                    rowValues.append(value);
                }
                matrix.append(std::move(rowValues));
            }
            if (destinationSelection.isEmpty()) {
                if (matrix.size() != rows
                    || std::any_of(matrix.cbegin(), matrix.cend(), [columns](const auto &row) {
                           return row.size() != columns;
                       })) {
                    QMessageBox::warning(this, QStringLiteral("Вставка"),
                        QStringLiteral("Размер таблицы в буфере не совпадает с калибровкой."));
                    return;
                }
            } else {
                const int matrixPointCount = std::accumulate(
                    matrix.cbegin(), matrix.cend(), 0,
                    [](int count, const QVector<double> &rowValues) {
                        return count + rowValues.size();
                    });
                if (matrixPointCount != destinationSelection.size()) {
                    QMessageBox::warning(this, QStringLiteral("Вставка"),
                        QStringLiteral("Чисел в буфере должно быть столько же, сколько выделенных точек."));
                    return;
                }
            }
            int index = 0;
            for (const auto &rowValues : matrix) {
                for (const double value : rowValues)
                    points.append(qMakePair(index++, value));
            }
        }
    } else {
        QMessageBox::information(this, QStringLiteral("Вставка"),
                                 QStringLiteral("В буфере нет точек калибровки."));
        return;
    }

    if (points.isEmpty()) {
        QMessageBox::information(this, QStringLiteral("Вставка"),
                                 QStringLiteral("В буфере нет точек калибровки."));
        return;
    }

    QVector<QPair<int, double>> changes;
    changes.reserve(points.size());
    if (!destinationSelection.isEmpty()) {
        if (destinationSelection.size() != points.size()) {
            QMessageBox::warning(this, QStringLiteral("Вставка"),
                QStringLiteral("Количество точек в буфере не совпадает с выделением."));
            return;
        }
        for (int point = 0; point < points.size(); ++point)
            changes.append(qMakePair(destinationSelection.at(point), points.at(point).second));
    } else if (pointSet && sourceSelectedPart) {
        for (const auto &point : points) {
            if (point.first >= cellCount) {
                QMessageBox::warning(this, QStringLiteral("Вставка"),
                    QStringLiteral("Выделенная часть не помещается в целевую калибровку."));
                return;
            }
            changes.append(point);
        }
    } else if (pointSet) {
        if (sourceRows != rows || sourceColumns != columns || points.size() != cellCount) {
            QMessageBox::warning(this, QStringLiteral("Вставка"),
                QStringLiteral("Размер исходной калибровки не совпадает с целевой."));
            return;
        }
        for (int index = 0; index < cellCount; ++index) {
            if (points.at(index).first != index) {
                QMessageBox::warning(this, QStringLiteral("Вставка"),
                                     QStringLiteral("В полном наборе отсутствуют точки."));
                return;
            }
            changes.append(qMakePair(index, points.at(index).second));
        }
    } else {
        QSet<int> seen;
        for (const auto &point : points) {
            if (point.first >= cellCount || seen.contains(point.first)) {
                QMessageBox::warning(this, QStringLiteral("Вставка"),
                    QStringLiteral("В буфере есть недопустимые или повторные индексы."));
                return;
            }
            seen.insert(point.first);
            changes.append(point);
        }
    }

    if (!writeCalibrationValues(changes)) {
        QMessageBox::warning(this, QStringLiteral("Вставка"),
                             QStringLiteral("Не удалось записать точки в BIN."));
        return;
    }
    statusBar()->showMessage(QStringLiteral("Вставлено точек: %1").arg(changes.size()), 3000);
}

void MainWindow::copyCalibrationAsImage()
{
    if (!document_.isOpen() || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size()) {
        QMessageBox::information(this, QStringLiteral("Копирование как рисунка"),
                                 QStringLiteral("Сначала выберите калибровку."));
        return;
    }
    const auto &calibration = visibleCalibrations_.at(activeCalibrationIndex_);
    if (calibration.recordKind != openj7::CalibrationRecordKind::Numeric
        || (calibration.rows <= 1 && calibration.columns <= 1)
        || viewStack_->currentWidget() != tablePage_) {
        QMessageBox::information(this, QStringLiteral("Копирование как рисунка"),
            QStringLiteral("Для копирования рисунка выберите вектор или карту."));
        return;
    }

    setMapView(true);
    QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
    const QPixmap image = plot_->grab();
    if (image.isNull()) {
        QMessageBox::warning(this, QStringLiteral("Копирование как рисунка"),
            QStringLiteral("Не удалось получить изображение графика калибровки."));
        return;
    }
    QApplication::clipboard()->setPixmap(image);
    statusBar()->showMessage(QStringLiteral("График калибровки скопирован как рисунок."), 3000);
}
