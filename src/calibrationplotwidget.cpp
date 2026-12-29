#include "calibrationplotwidget.h"

#include <QMouseEvent>
#include <QPainter>
#include <QPolygonF>
#include <QRubberBand>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

bool indicesFormGridLine(const QVector<int> &indices, int columns)
{
    if (indices.size() < 2 || columns <= 0)
        return false;
    const int firstRow = indices.first() / columns;
    const int firstColumn = indices.first() % columns;
    const int rowDelta = indices.last() / columns - firstRow;
    const int columnDelta = indices.last() % columns - firstColumn;
    const int scale = qMax(qAbs(rowDelta), qAbs(columnDelta));
    if (scale == 0)
        return false;
    for (const int index : indices) {
        const int pointRowDelta = index / columns - firstRow;
        const int pointColumnDelta = index % columns - firstColumn;
        const int cross = pointRowDelta * columnDelta - pointColumnDelta * rowDelta;
        if (qAbs(cross) > scale)
            return false;
    }
    return true;
}

}

CalibrationPlotWidget::CalibrationPlotWidget(QWidget *parent)
    : QWidget(parent)
{
    setMinimumHeight(260);
    setMouseTracking(true);
    selectionRubberBand_ = new QRubberBand(QRubberBand::Rectangle, this);
}

void CalibrationPlotWidget::setData(int rows, int columns, QVector<double> values,
                                    bool editable, double displayMinimum,
                                    double displayMaximum,
                                    std::function<void(int, double)> valueChanged,
                                    QString xAxisLabel, QString yAxisLabel,
                                    QString valueAxisLabel,
                                    QVector<double> xAxisValues,
                                    QVector<double> yAxisValues)
{
    const int newRows = qMax(1, rows);
    const int newColumns = qMax(1, columns);
    if (rows_ != newRows || columns_ != newColumns)
        zoomFactor_ = 1.0;
    rows_ = newRows;
    columns_ = newColumns;
    sliceIndex_ = qBound(0, sliceIndex_, rows_ - 1);
    values_ = std::move(values);
    editable_ = editable;
    displayMinimum_ = displayMinimum;
    displayMaximum_ = displayMaximum;
    valueChanged_ = std::move(valueChanged);
    xAxisLabel_ = std::move(xAxisLabel);
    yAxisLabel_ = std::move(yAxisLabel);
    valueAxisLabel_ = std::move(valueAxisLabel);
    xAxisValues_ = xAxisValues.size() == columns_ ? std::move(xAxisValues)
                                                   : QVector<double>{};
    yAxisValues_ = yAxisValues.size() == rows_ ? std::move(yAxisValues)
                                                : QVector<double>{};

    if (values_.isEmpty()) {
        displayMinimum_ = 0.0;
        displayMaximum_ = 1.0;
    } else {
        const auto bounds = std::minmax_element(values_.cbegin(), values_.cend());
        const double dataMinimum = *bounds.first;
        const double dataMaximum = *bounds.second;
        if (displayMinimum_ >= displayMaximum_) {
            displayMinimum_ = dataMinimum;
            displayMaximum_ = dataMaximum;
        }
        if (displayMinimum_ == displayMaximum_) {
            const double padding = qMax(1.0, std::abs(displayMinimum_) * 0.1);
            displayMinimum_ -= padding;
            displayMaximum_ += padding;
        }
    }

    if (rows_ > 1 && columns_ > 1 && threeDimensional_) {
        setCursor(Qt::OpenHandCursor);
        setToolTip(QStringLiteral(
            "ЛКМ — выбрать точку; Ctrl+ЛКМ — добавить точку. ПКМ и перетаскивание — вращение; колесо — масштаб."));
    } else {
        setCursor(editable_ && columns_ > 1
                      ? Qt::CrossCursor : Qt::ArrowCursor);
        setToolTip(editable_ ? QStringLiteral(
            "ЛКМ — выбрать точку; Ctrl+ЛКМ — добавить. Перетаскивание меняет значение; двойной щелчок открывает редактор.")
                             : QString());
    }
    update();
}

void CalibrationPlotWidget::setSelectionChanged(
    std::function<void(QVector<int>)> selectionChanged)
{
    selectionChanged_ = std::move(selectionChanged);
}

void CalibrationPlotWidget::setPointDoubleClicked(
    std::function<void(int, double)> pointDoubleClicked)
{
    pointDoubleClicked_ = std::move(pointDoubleClicked);
}

void CalibrationPlotWidget::setSelectedIndices(QVector<int> indices)
{
    indices.erase(std::remove_if(indices.begin(), indices.end(), [this](int index) {
        return index < 0 || index >= values_.size();
    }), indices.end());
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    if (selectedIndices_ == indices)
        return;
    selectedIndices_ = std::move(indices);
    update();
}

void CalibrationPlotWidget::setThreeDimensional(bool enabled)
{
    if (threeDimensional_ == enabled)
        return;
    threeDimensional_ = enabled;
    rotating_ = false;
    if (rows_ > 1 && columns_ > 1 && threeDimensional_) {
        setCursor(Qt::OpenHandCursor);
        setToolTip(QStringLiteral(
            "ЛКМ — выбрать точку; Ctrl+ЛКМ — добавить точку. ПКМ и перетаскивание — вращение; колесо — масштаб."));
    } else {
        setCursor(editable_ && columns_ > 1 ? Qt::CrossCursor : Qt::ArrowCursor);
        setToolTip(editable_ ? QStringLiteral(
            "ЛКМ — выбрать точку; Ctrl+ЛКМ — добавить. Перетаскивание меняет значение; двойной щелчок открывает редактор.")
                             : QString());
    }
    update();
}

void CalibrationPlotWidget::setSliceIndex(int row)
{
    const int nextIndex = qBound(0, row, rows_ - 1);
    if (sliceIndex_ == nextIndex)
        return;
    sliceIndex_ = nextIndex;
    update();
}

QSize CalibrationPlotWidget::minimumSizeHint() const
{
    return QSize(500, 300);
}

void CalibrationPlotWidget::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), QColor(238, 238, 238));

    if (values_.isEmpty()) {
        pointPositions_.clear();
        painter.setPen(Qt::darkGray);
        painter.drawText(rect(), Qt::AlignCenter, QStringLiteral("Нет данных для графика"));
        return;
    }

    if (rows_ <= 1 || columns_ <= 1 || !threeDimensional_) {
        const QRectF area = QRectF(rect()).adjusted(68, 18, -18, -70);
        const int rowOffset = rows_ > 1 ? sliceIndex_ * columns_ : 0;
        const int pointCount = qMin(columns_, values_.size() - rowOffset);
        pointPositions_.fill(QPointF(-1000.0, -1000.0), values_.size());
        if (pointCount <= 0)
            return;
        painter.setPen(QPen(QColor(35, 35, 35), 1));
        painter.setBrush(QColor(244, 244, 244));
        painter.drawRect(area);

        QPen gridPen(QColor(130, 130, 130), 1, Qt::DotLine);
        painter.setPen(gridPen);
        for (int line = 1; line < 10; ++line) {
            const qreal x = area.left() + area.width() * line / 10.0;
            painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
        }
        for (int line = 1; line < 10; ++line) {
            const qreal y = area.top() + area.height() * line / 10.0;
            painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        }

        painter.setPen(Qt::black);
        const double valueSpan = displayMaximum_ - displayMinimum_;
        for (int tick = 0; tick <= 10; ++tick) {
            const qreal fraction = tick / 10.0;
            const qreal y = area.top() + area.height() * fraction;
            const double value = displayMaximum_ - valueSpan * fraction;
            painter.drawText(QRectF(3, y - 9, area.left() - 9, 18), Qt::AlignRight,
                             QString::number(value, 'g', 6));
        }

        const int xTickCount = qMin(11, pointCount);
        for (int tick = 0; tick < xTickCount; ++tick) {
            const int index = xTickCount == 1 ? 0
                : qRound(tick * (pointCount - 1) / qreal(xTickCount - 1));
            const qreal x = area.left()
                + area.width() * axisFraction(index, columns_, xAxisValues_);
            painter.drawText(QRectF(x - 22, area.bottom() + 4, 44, 16), Qt::AlignCenter,
                             axisTickLabel(index, columns_, xAxisValues_));
        }
        QString xLabel = xAxisLabel_.isEmpty()
            ? QStringLiteral("Номер точки") : xAxisLabel_.simplified();
        if (xAxisValues_.size() != columns_ && !xAxisLabel_.isEmpty())
            xLabel += QStringLiteral(" · номер точки");
        painter.drawText(QRectF(area.left(), area.bottom() + 23, area.width(), 20),
                         Qt::AlignCenter, xLabel);
        painter.save();
        painter.translate(16, area.center().y());
        painter.rotate(-90);
        painter.drawText(QRectF(-area.height() * 0.5, -10, area.height(), 20),
                         Qt::AlignCenter, valueAxisLabel_.isEmpty()
                             ? QStringLiteral("Значение BIN") : valueAxisLabel_);
        painter.restore();
        if (rows_ > 1) {
            const QString sliceName = yAxisValues_.size() == rows_
                ? QStringLiteral("%1 = %2").arg(yAxisLabel_.isEmpty()
                                                    ? QStringLiteral("Y")
                                                    : yAxisLabel_)
                      .arg(axisTickLabel(sliceIndex_, rows_, yAxisValues_))
                : (yAxisLabel_.isEmpty()
                       ? QStringLiteral("Срез %1").arg(sliceIndex_)
                       : QStringLiteral("%1 · номер точки %2")
                             .arg(yAxisLabel_).arg(sliceIndex_));
            painter.drawText(QRectF(0, 0, width(), 20), Qt::AlignCenter, sliceName);
        }

        if (pointCount == 1) {
            const QPointF point(area.center().x(),
                                vectorPoint(0, values_.at(rowOffset)).y());
            pointPositions_[rowOffset] = point;
            painter.setBrush(QColor(0, 76, 128));
            painter.drawRect(QRectF(point.x() - 4, point.y() - 4, 8, 8));
            return;
        }

        QPolygonF line;
        for (int index = 0; index < pointCount; ++index)
            line.append(vectorPoint(index, values_.at(rowOffset + index)));
        painter.setPen(QPen(QColor(35, 102, 153), 2));
        painter.setBrush(Qt::NoBrush);
        painter.drawPolyline(line);
        for (int index = 0; index < pointCount; ++index) {
            const QPointF point = line.at(index);
            const int valueIndex = rowOffset + index;
            pointPositions_[valueIndex] = point;
            painter.setPen(QPen(Qt::black, 1));
            painter.setBrush(QColor(0, 76, 128));
            painter.drawRect(QRectF(point.x() - 3.5, point.y() - 3.5, 7, 7));
            if (selectedIndices_.contains(valueIndex)) {
                painter.setPen(QPen(QColor(190, 25, 25), 2));
                painter.setBrush(Qt::NoBrush);
                painter.drawEllipse(point, 7.0, 7.0);
            }
            if (pointCount <= 24 || index % qMax(1, pointCount / 12) == 0) {
                painter.setPen(QColor(165, 35, 35));
                painter.drawText(QRectF(point.x() - 23, point.y() - 20, 46, 16),
                                 Qt::AlignCenter,
                                 QString::number(values_.at(rowOffset + index), 'g', 6));
            }
        }
        bool sameRow = true;
        bool sameColumn = true;
        int selectedRow = -1;
        int selectedColumn = -1;
        QPolygonF selectedLine;
        for (const int index : selectedIndices_) {
            if (selectedRow < 0) {
                selectedRow = index / columns_;
                selectedColumn = index % columns_;
            }
            sameRow = sameRow && index / columns_ == selectedRow;
            sameColumn = sameColumn && index % columns_ == selectedColumn;
            if (index >= 0 && index < pointPositions_.size()
                && pointPositions_.at(index).x() >= 0.0)
                selectedLine.append(pointPositions_.at(index));
        }
        if (selectedLine.size() > 1 && (sameRow || sameColumn)) {
            painter.setPen(QPen(QColor(255, 242, 120), 6, Qt::SolidLine,
                                Qt::RoundCap, Qt::RoundJoin));
            painter.drawPolyline(selectedLine);
            painter.setPen(QPen(QColor(190, 25, 25), 2, Qt::SolidLine,
                                Qt::RoundCap, Qt::RoundJoin));
            painter.drawPolyline(selectedLine);
        }
        return;
    }

    struct ProjectedPoint {
        qreal x;
        qreal y;
        qreal depth;
    };
    struct SurfaceCell {
        int row;
        int column;
        qreal depth;
    };

    const QRectF area = QRectF(rect()).adjusted(76, 40, -62, -72);
    constexpr qreal pi = 3.14159265358979323846;
    const qreal azimuth = azimuthDegrees_ * pi / 180.0;
    const qreal elevation = elevationDegrees_ * pi / 180.0;
    const qreal cosAzimuth = std::cos(azimuth);
    const qreal sinAzimuth = std::sin(azimuth);
    const qreal cosElevation = std::cos(elevation);
    const qreal sinElevation = std::sin(elevation);

    const auto project = [=](qreal xPart, qreal yPart, qreal zPart) {
        const qreal x = (xPart - 0.5) * 2.0;
        const qreal y = (yPart - 0.5) * 1.35;
        const qreal rotatedX = x * cosAzimuth - y * sinAzimuth;
        const qreal rotatedY = x * sinAzimuth + y * cosAzimuth;
        return ProjectedPoint{rotatedX,
                              rotatedY * cosElevation - zPart * sinElevation,
                              rotatedY * sinElevation + zPart * cosElevation};
    };

    qreal minimumX = 1e9;
    qreal maximumX = -1e9;
    qreal minimumY = 1e9;
    qreal maximumY = -1e9;
    for (int x = 0; x <= 1; ++x) {
        for (int y = 0; y <= 1; ++y) {
            for (int z = 0; z <= 1; ++z) {
                const ProjectedPoint point = project(x, y, z);
                minimumX = qMin(minimumX, point.x);
                maximumX = qMax(maximumX, point.x);
                minimumY = qMin(minimumY, point.y);
                maximumY = qMax(maximumY, point.y);
            }
        }
    }
    const qreal scale = qMin(area.width() / qMax<qreal>(0.01, maximumX - minimumX),
                             area.height() / qMax<qreal>(0.01, maximumY - minimumY))
        * 0.84 * zoomFactor_;
    const qreal centerX = (minimumX + maximumX) * 0.5;
    const qreal centerY = (minimumY + maximumY) * 0.5;
    const auto screenPoint = [&](qreal xPart, qreal yPart, qreal zPart) {
        const ProjectedPoint point = project(xPart, yPart, zPart);
        return QPointF(area.center().x() + (point.x - centerX) * scale,
                       area.center().y() - (point.y - centerY) * scale);
    };
    const auto depthAt = [&](qreal xPart, qreal yPart) {
        return project(xPart, yPart, 0.0).depth;
    };

    const qreal valueRange = qMax<qreal>(1e-12, displayMaximum_ - displayMinimum_);
    const auto normalized = [this, valueRange](double value) {
        return qBound(0.0, (static_cast<qreal>(value) - displayMinimum_) / valueRange, 1.0);
    };
    const auto pointFor = [&](int row, int column) {
        const qreal xPart = axisFraction(column, columns_, xAxisValues_);
        const qreal yPart = axisFraction(row, rows_, yAxisValues_);
        const int index = row * columns_ + column;
        const qreal zPart = index < values_.size() ? normalized(values_.at(index)) : 0.0;
        return screenPoint(xPart, yPart, zPart);
    };

    pointPositions_.fill(QPointF(-1000.0, -1000.0), values_.size());
    for (int row = 0; row < rows_; ++row) {
        for (int column = 0; column < columns_; ++column) {
            const int index = row * columns_ + column;
            if (index < pointPositions_.size())
                pointPositions_[index] = pointFor(row, column);
        }
    }

    painter.setPen(QPen(QColor(145, 145, 145), 1, Qt::DotLine));
    for (int tick = 0; tick <= 4; ++tick) {
        const qreal part = tick / 4.0;
        painter.drawLine(screenPoint(0.0, part, 0.0), screenPoint(1.0, part, 0.0));
        painter.drawLine(screenPoint(part, 0.0, 0.0), screenPoint(part, 1.0, 0.0));
        painter.drawLine(screenPoint(0.0, 1.0, part), screenPoint(1.0, 1.0, part));
        painter.drawLine(screenPoint(0.0, part, 0.0), screenPoint(0.0, part, 1.0));
    }

    QVector<SurfaceCell> cells;
    cells.reserve(qMax(0, rows_ - 1) * qMax(0, columns_ - 1));
    for (int row = 0; row < rows_ - 1; ++row) {
        for (int column = 0; column < columns_ - 1; ++column) {
            const int a = row * columns_ + column;
            const int b = a + 1;
            const int c = a + columns_ + 1;
            const int d = a + columns_;
            if (c >= values_.size())
                continue;
            const qreal depth = (project(axisFraction(column, columns_, xAxisValues_),
                                         axisFraction(row, rows_, yAxisValues_),
                                         normalized(values_.at(a))).depth
                                 + project(axisFraction(column + 1, columns_, xAxisValues_),
                                           axisFraction(row, rows_, yAxisValues_),
                                           normalized(values_.at(b))).depth
                                 + project(axisFraction(column + 1, columns_, xAxisValues_),
                                           axisFraction(row + 1, rows_, yAxisValues_),
                                           normalized(values_.at(c))).depth
                                 + project(axisFraction(column, columns_, xAxisValues_),
                                           axisFraction(row + 1, rows_, yAxisValues_),
                                           normalized(values_.at(d))).depth) * 0.25;
            cells.append({row, column, depth});
        }
    }
    std::sort(cells.begin(), cells.end(), [](const SurfaceCell &left,
                                              const SurfaceCell &right) {
        return left.depth < right.depth;
    });

    for (const SurfaceCell &cell : cells) {
        const int a = cell.row * columns_ + cell.column;
        const int b = a + 1;
        const int c = a + columns_ + 1;
        const int d = a + columns_;
        const qreal level = (normalized(values_.at(a)) + normalized(values_.at(b))
                             + normalized(values_.at(c)) + normalized(values_.at(d))) * 0.25;
        const int hue = qBound(0, 245 - qRound(level * 245.0), 245);
        painter.setBrush(QColor::fromHsv(hue, 170, 245));
        painter.setPen(QPen(QColor(35, 35, 35), 1));
        QPolygonF polygon;
        polygon << pointFor(cell.row, cell.column)
                << pointFor(cell.row, cell.column + 1)
                << pointFor(cell.row + 1, cell.column + 1)
                << pointFor(cell.row + 1, cell.column);
        painter.drawPolygon(polygon);
    }

    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(25, 25, 25), 1));
    for (int row = 0; row < rows_; ++row) {
        QPolygonF line;
        for (int column = 0; column < columns_; ++column)
            line.append(pointFor(row, column));
        if (line.size() > 1)
            painter.drawPolyline(line);
    }
    for (int column = 0; column < columns_; ++column) {
        QPolygonF line;
        for (int row = 0; row < rows_; ++row)
            line.append(pointFor(row, column));
        if (line.size() > 1)
            painter.drawPolyline(line);
    }

    painter.setPen(QPen(QColor(20, 20, 20), 1));
    painter.setBrush(QColor(0, 76, 128));
    for (const QPointF &point : pointPositions_)
        painter.drawRect(QRectF(point.x() - 2.5, point.y() - 2.5, 5.0, 5.0));
    bool sameRow = true;
    bool sameColumn = true;
    int selectedRow = -1;
    int selectedColumn = -1;
    QPolygonF selectedLine;
    for (const int index : selectedIndices_) {
        if (index < 0 || index >= pointPositions_.size())
            continue;
        if (selectedRow < 0) {
            selectedRow = index / columns_;
            selectedColumn = index % columns_;
        }
        sameRow = sameRow && index / columns_ == selectedRow;
        sameColumn = sameColumn && index % columns_ == selectedColumn;
        selectedLine.append(pointPositions_.at(index));
    }
    if (selectedLine.size() > 1 && indicesFormGridLine(selectedIndices_, columns_)) {
        painter.setPen(QPen(QColor(255, 242, 120), 6, Qt::SolidLine,
                            Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(selectedLine);
        painter.setPen(QPen(QColor(190, 25, 25), 2, Qt::SolidLine,
                            Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(selectedLine);
    }
    for (const int index : selectedIndices_) {
        if (index < 0 || index >= pointPositions_.size())
            continue;
        const QPointF point = pointPositions_.at(index);
        painter.setPen(QPen(QColor(185, 20, 20), 2));
        painter.setBrush(QColor(255, 242, 120));
        painter.drawEllipse(point, 6.0, 6.0);
    }

    const qreal frontY = depthAt(0.5, 0.0) > depthAt(0.5, 1.0) ? 0.0 : 1.0;
    const qreal frontX = depthAt(0.0, 0.5) > depthAt(1.0, 0.5) ? 0.0 : 1.0;
    qreal zAxisX = 0.0;
    qreal zAxisY = 0.0;
    qreal frontDepth = -1e9;
    for (int x = 0; x <= 1; ++x) {
        for (int y = 0; y <= 1; ++y) {
            const qreal pointDepth = depthAt(x, y);
            if (pointDepth > frontDepth) {
                frontDepth = pointDepth;
                zAxisX = x;
                zAxisY = y;
            }
        }
    }

    painter.setPen(QPen(QColor(20, 20, 20), 1.5));
    painter.drawLine(screenPoint(0.0, frontY, 0.0), screenPoint(1.0, frontY, 0.0));
    painter.drawLine(screenPoint(frontX, 0.0, 0.0), screenPoint(frontX, 1.0, 0.0));
    painter.drawLine(screenPoint(zAxisX, zAxisY, 0.0), screenPoint(zAxisX, zAxisY, 1.0));

    const auto tickCount = [](int cellsCount) { return qMin(9, qMax(2, cellsCount)); };
    const int xTicks = tickCount(columns_);
    for (int tick = 0; tick < xTicks; ++tick) {
        const int index = qRound(tick * (columns_ - 1) / qreal(xTicks - 1));
        const qreal part = axisFraction(index, columns_, xAxisValues_);
        const QPointF point = screenPoint(part, frontY, 0.0);
        painter.drawLine(point, point + QPointF(0, 5));
        painter.drawText(QRectF(point.x() - 20, point.y() + 4, 40, 16), Qt::AlignCenter,
                         axisTickLabel(index, columns_, xAxisValues_));
    }
    const int yTicks = tickCount(rows_);
    for (int tick = 0; tick < yTicks; ++tick) {
        const int index = qRound(tick * (rows_ - 1) / qreal(yTicks - 1));
        const qreal part = axisFraction(index, rows_, yAxisValues_);
        const QPointF point = screenPoint(frontX, part, 0.0);
        painter.drawLine(point, point + QPointF(-5, 0));
        painter.drawText(QRectF(point.x() - 41, point.y() - 8, 34, 16), Qt::AlignRight,
                         axisTickLabel(index, rows_, yAxisValues_));
    }
    for (int tick = 0; tick <= 8; ++tick) {
        const qreal part = tick / 8.0;
        const QPointF point = screenPoint(zAxisX, zAxisY, part);
        const double value = displayMinimum_
            + part * (displayMaximum_ - displayMinimum_);
        painter.drawLine(point, point + QPointF(-5, 0));
        painter.drawText(QRectF(point.x() - 52, point.y() - 8, 43, 16), Qt::AlignRight,
                         QString::number(value, 'g', 6));
    }

    QString xLabel = xAxisLabel_.isEmpty()
        ? QStringLiteral("Столбцы") : xAxisLabel_.simplified();
    QString yLabel = yAxisLabel_.isEmpty()
        ? QStringLiteral("Строки") : yAxisLabel_.simplified();
    if (xAxisValues_.size() != columns_ && !xAxisLabel_.isEmpty())
        xLabel += QStringLiteral(" · номер точки");
    if (yAxisValues_.size() != rows_ && !yAxisLabel_.isEmpty())
        yLabel += QStringLiteral(" · номер точки");
    const QString zLabel = valueAxisLabel_.isEmpty()
        ? QStringLiteral("Значение BIN") : valueAxisLabel_.simplified();
    painter.setPen(Qt::black);
    painter.drawText(QRectF(0, height() - 25, width(), 20), Qt::AlignCenter,
                     QStringLiteral("X: %1").arg(xLabel));
    painter.drawText(QRectF(width() - 270, 21, 260, 18), Qt::AlignRight,
                     QStringLiteral("Y: %1").arg(yLabel));
    painter.save();
    painter.translate(17, area.center().y());
    painter.rotate(-90);
    painter.drawText(QRectF(-area.height() * 0.5, -10, area.height(), 20), Qt::AlignCenter,
                     QStringLiteral("Z: %1").arg(zLabel));
    painter.restore();
    painter.drawText(QRectF(0, 0, width(), 22), Qt::AlignCenter,
                     QStringLiteral("Поверхность карты · ПКМ: вращение · колесо: масштаб"));
}

void CalibrationPlotWidget::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton && rows_ > 1 && columns_ > 1
        && threeDimensional_) {
        rotating_ = true;
        lastMousePosition_ = event->pos();
        setCursor(Qt::ClosedHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        const int index = pointIndexAt(event->pos());
        if (index >= 0) {
            selectPoint(index, event->modifiers().testFlag(Qt::ControlModifier));
            pressedPointIndex_ = index;
            lastMousePosition_ = event->pos();
            draggingPoint_ = false;
            event->accept();
            return;
        }
        if (!(rows_ > 1 && columns_ > 1 && threeDimensional_)) {
            rectangleSelectionAdditive_ = event->modifiers().testFlag(Qt::ControlModifier);
            if (!rectangleSelectionAdditive_)
                selectPoint(-1, false);
            pressedPointIndex_ = -1;
            pressPosition_ = event->pos();
            selectingRectangle_ = true;
            selectionRubberBand_->setGeometry(QRect(pressPosition_, QSize()));
            selectionRubberBand_->show();
            event->accept();
            return;
        }
        if (!event->modifiers().testFlag(Qt::ControlModifier))
            selectPoint(-1, false);
    }
    QWidget::mousePressEvent(event);
}

void CalibrationPlotWidget::mouseMoveEvent(QMouseEvent *event)
{
    if (rotating_ && (event->buttons() & Qt::RightButton)) {
        const QPoint delta = event->pos() - lastMousePosition_;
        lastMousePosition_ = event->pos();
        azimuthDegrees_ += delta.x() * 0.65;
        elevationDegrees_ = qBound<qreal>(-75.0, elevationDegrees_ + delta.y() * 0.55, 75.0);
        update();
        event->accept();
        return;
    }
    if (selectingRectangle_ && (event->buttons() & Qt::LeftButton)) {
        selectionRubberBand_->setGeometry(QRect(pressPosition_, event->pos()).normalized());
        event->accept();
        return;
    }
    if (pressedPointIndex_ >= 0 && editable_ && (event->buttons() & Qt::LeftButton)
        && !(rows_ > 1 && columns_ > 1 && threeDimensional_)) {
        if ((event->pos() - lastMousePosition_).manhattanLength() >= 3)
            draggingPoint_ = true;
        if (draggingPoint_)
            editPointAt(event->pos());
        event->accept();
        return;
    }
    QWidget::mouseMoveEvent(event);
}

void CalibrationPlotWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton && rotating_) {
        rotating_ = false;
        setCursor(Qt::OpenHandCursor);
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        if (selectingRectangle_) {
            const QRectF selectionRect = QRectF(selectionRubberBand_->geometry()).normalized();
            selectionRubberBand_->hide();
            QVector<int> indices;
            for (int index = 0; index < pointPositions_.size(); ++index) {
                if (selectionRect.contains(pointPositions_.at(index)))
                    indices.append(index);
            }
            selectIndices(std::move(indices), rectangleSelectionAdditive_);
            selectingRectangle_ = false;
            rectangleSelectionAdditive_ = false;
        }
        pressedPointIndex_ = -1;
        draggingPoint_ = false;
    }
    QWidget::mouseReleaseEvent(event);
}

void CalibrationPlotWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        const int index = pointIndexAt(event->pos());
        if (index >= 0) {
            selectPoint(index, event->modifiers().testFlag(Qt::ControlModifier));
            if (editable_ && pointDoubleClicked_ && index < values_.size())
                pointDoubleClicked_(index, values_.at(index));
            event->accept();
            return;
        }
    }
    QWidget::mouseDoubleClickEvent(event);
}

void CalibrationPlotWidget::wheelEvent(QWheelEvent *event)
{
    if (rows_ <= 1 || columns_ <= 1) {
        QWidget::wheelEvent(event);
        return;
    }

    qreal steps = event->angleDelta().y() / 120.0;
    if (steps == 0.0 && !event->pixelDelta().isNull())
        steps = event->pixelDelta().y() / 120.0;
    if (steps == 0.0) {
        event->ignore();
        return;
    }

    zoomFactor_ = qBound<qreal>(0.35, zoomFactor_ * std::pow(1.15, steps), 4.0);
    update();
    event->accept();
}

int CalibrationPlotWidget::pointIndexAt(const QPoint &position) const
{
    int nearestIndex = -1;
    qreal nearestDistance = 18.0 * 18.0;
    for (int index = 0; index < pointPositions_.size(); ++index) {
        const QPointF delta = pointPositions_.at(index) - position;
        const qreal distance = delta.x() * delta.x() + delta.y() * delta.y();
        if (distance <= nearestDistance) {
            nearestDistance = distance;
            nearestIndex = index;
        }
    }
    if (nearestIndex >= 0)
        return nearestIndex;
    if (rows_ > 1 && columns_ > 1 && threeDimensional_
        && QRectF(rect()).adjusted(76, 40, -62, -72).contains(position)) {
        qreal distance = std::numeric_limits<qreal>::max();
        for (int index = 0; index < pointPositions_.size(); ++index) {
            const QPointF delta = pointPositions_.at(index) - position;
            const qreal candidate = delta.x() * delta.x() + delta.y() * delta.y();
            if (candidate < distance) {
                distance = candidate;
                nearestIndex = index;
            }
        }
    }
    return nearestIndex;
}

void CalibrationPlotWidget::selectPoint(int index, bool additive)
{
    QVector<int> next;
    if (index >= 0 && index < values_.size()) {
        next.append(index);
    }
    selectIndices(std::move(next), additive);
}

void CalibrationPlotWidget::selectIndices(QVector<int> indices, bool additive)
{
    QVector<int> next = additive ? selectedIndices_ : QVector<int>{};
    next += indices;
    std::sort(next.begin(), next.end());
    next.erase(std::unique(next.begin(), next.end()), next.end());
    if (next == selectedIndices_)
        return;
    selectedIndices_ = std::move(next);
    update();
    if (selectionChanged_)
        selectionChanged_(selectedIndices_);
}

void CalibrationPlotWidget::editPointAt(const QPoint &position)
{
    if (!editable_ || !valueChanged_ || pressedPointIndex_ < 0
        || pressedPointIndex_ >= values_.size())
        return;
    const QRectF area = QRectF(rect()).adjusted(68, 18, -18, -70);
    if (!area.contains(position))
        return;
    const qreal y = qBound<qreal>(0.0, (position.y() - area.top()) / area.height(), 1.0);
    const double value = qBound(displayMinimum_,
                                displayMaximum_ - y * (displayMaximum_ - displayMinimum_),
                                displayMaximum_);
    if (values_.at(pressedPointIndex_) != value)
        valueChanged_(pressedPointIndex_, value);
}

QPointF CalibrationPlotWidget::vectorPoint(int index, double value) const
{
    const QRectF area = QRectF(rect()).adjusted(68, 18, -18, -70);
    const qreal x = columns_ <= 1 ? area.center().x()
        : area.left() + area.width() * axisFraction(index, columns_, xAxisValues_);
    const double span = static_cast<double>(displayMaximum_ - displayMinimum_);
    const qreal normalized = span == 0.0 ? 0.5
        : qBound(0.0, (static_cast<double>(value) - displayMinimum_) / span, 1.0);
    return QPointF(x, area.bottom() - area.height() * normalized);
}

qreal CalibrationPlotWidget::axisFraction(
    int index, int count, const QVector<double> &coordinates) const
{
    if (count <= 1)
        return 0.5;
    if (coordinates.size() == count) {
        const double first = coordinates.first();
        const double last = coordinates.last();
        const double span = last - first;
        if (std::isfinite(first) && std::isfinite(last) && span != 0.0) {
            const double fraction = (coordinates.at(qBound(0, index, count - 1))
                                     - first) / span;
            if (std::isfinite(fraction))
                return qBound(0.0, fraction, 1.0);
        }
    }
    return qBound(0.0, index / static_cast<qreal>(count - 1), 1.0);
}

QString CalibrationPlotWidget::axisTickLabel(
    int index, int count, const QVector<double> &coordinates) const
{
    const int safeIndex = qBound(0, index, qMax(0, count - 1));
    if (coordinates.size() == count
        && std::isfinite(coordinates.at(safeIndex)))
        return QString::number(coordinates.at(safeIndex), 'g', 6);
    return QString::number(safeIndex);
}
