#pragma once

#include <QPointF>
#include <QString>
#include <QWidget>
#include <QVector>

#include <functional>

class QWheelEvent;
class QRubberBand;

class CalibrationPlotWidget final : public QWidget {
public:
    explicit CalibrationPlotWidget(QWidget *parent = nullptr);

    void setData(int rows, int columns, QVector<qint64> values, bool editable,
                 qint64 storageMinimum, qint64 storageMaximum,
                 std::function<void(int, qint64)> valueChanged,
                 QString xAxisLabel = {}, QString yAxisLabel = {},
                 QString valueAxisLabel = {});
    void setSelectionChanged(std::function<void(QVector<int>)> selectionChanged);
    void setPointDoubleClicked(std::function<void(int, qint64)> pointDoubleClicked);
    void setSelectedIndices(QVector<int> indices);
    void setThreeDimensional(bool enabled);
    void setSliceIndex(int row);

    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    int pointIndexAt(const QPoint &position) const;
    void selectPoint(int index, bool additive);
    void selectIndices(QVector<int> indices, bool additive);
    void editPointAt(const QPoint &position);
    QPointF vectorPoint(int index, qint64 value) const;

    int rows_ = 1;
    int columns_ = 1;
    QVector<qint64> values_;
    QVector<QPointF> pointPositions_;
    QVector<int> selectedIndices_;
    QRubberBand *selectionRubberBand_ = nullptr;
    bool editable_ = false;
    qint64 storageMinimum_ = 0;
    qint64 storageMaximum_ = 255;
    qint64 displayMinimum_ = 0;
    qint64 displayMaximum_ = 1;
    QString xAxisLabel_;
    QString yAxisLabel_;
    QString valueAxisLabel_;
    QPoint lastMousePosition_;
    QPoint pressPosition_;
    qreal azimuthDegrees_ = -35.0;
    qreal elevationDegrees_ = 25.0;
    qreal zoomFactor_ = 1.0;
    int sliceIndex_ = 0;
    int pressedPointIndex_ = -1;
    bool threeDimensional_ = true;
    bool rotating_ = false;
    bool draggingPoint_ = false;
    bool selectingRectangle_ = false;
    bool rectangleSelectionAdditive_ = false;
    std::function<void(int, qint64)> valueChanged_;
    std::function<void(QVector<int>)> selectionChanged_;
    std::function<void(int, qint64)> pointDoubleClicked_;
};
